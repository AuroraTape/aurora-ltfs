/*
**
**  AA_Copyright_BEGIN
**
**
**  Copyright 2027,      Aurora Tape Project contributors. All rights reserved.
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
** COMPONENT NAME:  Aurora LTFS
**
** FILE NAME:       libaltfschanger/tapelib.h
**
** DESCRIPTION:     A tape library for a front end: its cartridges and drives, the
**                  actions on them and the volumes of its cartridges. Linux only.
**
*************************************************************************************
*/

#ifndef __tapelib_h__
#define __tapelib_h__

#ifdef __cplusplus
extern "C" {
#endif

#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>

#include "libltfs/ltfs_fsops.h"

struct ltfs_volume;
struct tape_ops;
struct changer_ops;
struct tapelib;

/* What is known of a library is kept under <this>/<serial>/state; cache is next to it */
#define TAPELIB_DEFAULT_DATA_DIR "/var/lib/altfs/tapelib"

/* The unit of tapelib_capacity() */
#define TAPELIB_BLOCK_SIZE (1024 * 1024)

/**
 * What the front end does for the library. The library moves, loads and mounts a volume
 * in memory, and forks; the front end is the one that shows the files of the volume.
 * priv is passed to every function. A front end that serves no volume leaves prepare and
 * serve NULL: the mount of a volume is then refused.
 */
struct tapelib_host {
	/**
	 * Mount the volume in memory and get ready to serve it, in the process of the library.
	 * What can fail on the tape fails here.
	 * @param barcode the cartridge
	 * @param serial the drive that holds it
	 * @param vol the volume structure of the drive: its device is open
	 * @param read_only mount the volume read-only
	 * @param mount in and out: what the front end keeps for the volumes of this drive.
	 *              NULL at the first mount with the drive.
	 * @return 0 on success or a negative value on error
	 */
	int (*prepare)(const char *barcode, const char *serial, struct ltfs_volume *vol, bool read_only,
				   void **mount, void *priv);
	/**
	 * Serve the volume that prepare made ready until it is asked to stop, and unmount it.
	 * Called in a child process of its own, which ends when the function returns.
	 * @return 0 when the volume was unmounted cleanly
	 */
	int (*serve)(void *mount, void *priv);
	/** Is the volume of the cartridge served now? */
	bool (*is_served)(const char *barcode, void *priv);
	/**
	 * Ask that the volume of the cartridge is served no more.
	 * @param lazy the process that served it is gone: take away what it left
	 * @return true when the request went through
	 */
	bool (*release)(const char *barcode, bool lazy, void *priv);
	/** Free what prepare kept for a drive */
	void (*forget)(void *mount, void *priv);
	/** The user who asks, for a function of tapelib_fsops that is running now */
	uid_t (*caller_uid)(void *priv);
	void *priv;
};

struct tapelib_opts {
	const char *devname;              /**< The medium changer */
	struct changer_ops *changer_ops;  /**< Its backend */
	struct tape_ops *tape_ops;        /**< The backend of the drives */
	void *args;                       /**< struct fuse_args: the options the backends take theirs from */
	const char *drives;               /**< Serial numbers of the drives to use from the start, a:b:c, or NULL */
	const char *data_dir;             /**< Instead of TAPELIB_DEFAULT_DATA_DIR, or NULL */
	bool index_cache;                 /**< Make the directory for the index cache of the volumes */
	bool read_only;                   /**< Mount every volume read-only */
	const char *mountpoint;           /**< Where the front end shows the tree, for the texts, or NULL */
	struct tapelib_host host;
};

int tapelib_open(struct tapelib **handle, const struct tapelib_opts *opts);
const char *tapelib_serial(const struct tapelib *tl);
const char *tapelib_cache_dir(const struct tapelib *tl);

/**
 * The sums over the cartridges whose capacity a drive has told, in blocks of
 * TAPELIB_BLOCK_SIZE: all of it, what is left, and what is left on the cartridges that
 * can be written now.
 */
int tapelib_capacity(struct tapelib *tl, uint64_t *blocks, uint64_t *free_blocks, uint64_t *writable_blocks);

/**
 * Stop: no new action, the running ones are waited for, the volumes are unmounted and the
 * cartridges go back to storage. The front end has stopped showing the tree by now.
 */
void tapelib_stop(struct tapelib *tl);
void tapelib_close(struct tapelib *tl);

/*
 * The actions. Each one checks what it is given against what the changer says now and
 * starts the action on the drive; it does not wait for the end. tapelib_drive_wait()
 * does, and gives the result. The tree of tapelib_fsops calls the same functions.
 *
 * They return 0 when the action started, or a negative code of ltfs_error.h that says why
 * not: see "Tape library" and "Medium changer layer" there, for example
 * -LTFS_BARCODE_NOT_FOUND, -LTFS_DRIVE_NOT_USED, -LTFS_DRIVE_ACTION_RUNNING,
 * -LTFS_TAPE_NOT_IN_STORAGE or -LTFS_LIBRARY_STOPPING. No function of the tape library
 * returns an errno: a front end turns the code into what it answers with.
 */

/** Ask the changer what it holds now. 0, -LTFS_CHANGER_NOT_READY or -LTFS_CHANGER_NO_ANSWER. */
int tapelib_refresh(struct tapelib *tl);

/** Take a drive of the changer into use: open and reserve it. */
int tapelib_drive_use(struct tapelib *tl, const char *serial);
/** Give a drive up. Refused while it has a volume. */
int tapelib_drive_exclude(struct tapelib *tl, const char *serial);

/** Take a cartridge back into use. Done at the return: there is no action to wait for. */
int tapelib_tape_use(struct tapelib *tl, const char *barcode);
/** Take a cartridge out of use. Done at the return. Refused while it is in a drive. */
int tapelib_tape_exclude(struct tapelib *tl, const char *barcode);

/** Move a cartridge from storage into a drive and load it. */
int tapelib_tape_move(struct tapelib *tl, const char *barcode, const char *serial);
/** Move the cartridge in a drive back to storage. Its volume is unmounted first. */
int tapelib_tape_return(struct tapelib *tl, const char *barcode, const char *serial);
/** Put the cartridge next, from storage, in the place of the one in the drive. */
int tapelib_tape_exchange(struct tapelib *tl, const char *serial, const char *barcode, const char *next);

/** Mount the volume of a cartridge with a drive. The cartridge is moved there if needed. */
int tapelib_volume_mount(struct tapelib *tl, const char *barcode, const char *serial);
/** Unmount the volume of the cartridge in a drive. The cartridge stays in the drive. */
int tapelib_volume_unmount(struct tapelib *tl, const char *barcode, const char *serial);

/*
 * The actions on the volume of the cartridge in a drive. The cartridge is the one in the
 * drive, or the action is refused (-LTFS_TAPE_NOT_IN_DRIVE): move it there first. A
 * cartridge with a recorded read error is refused (-LTFS_TAPE_HAS_READ_ERRORS), and so is
 * one that the drive only reads (-LTFS_DRIVE_READS_ONLY). opts may be NULL for the
 * defaults, except for a rollback.
 */

/** What a format is asked for. All zero: the defaults. */
struct tapelib_format_opts {
	const char *volume_name;  /**< NULL for none; less than 256 bytes */
	const char *rules;        /**< data placement rules, NULL for none; less than 512 bytes */
	unsigned long blocksize;  /**< 0: the default, or what the drive can take when that is less */
	int density;              /**< density code to write; 0: what the drive writes by default */
	bool force;               /**< also over a volume that is there */
	bool no_compression;
	bool keep_capacity;
	bool destructive;         /**< FORMAT MEDIUM in its destructive form */
};

/** What an unformat is asked for. All zero: the defaults. */
struct tapelib_unformat_opts {
	bool destructive;         /**< FORMAT MEDIUM in its destructive form */
	bool long_wipe;           /**< a long erase of the whole tape after it */
};

/** What a check is asked for. All zero: check, and repair what needs no more than that. */
struct tapelib_check_opts {
	bool deep_recovery;       /**< recover a missing EOD */
	bool full_recovery;       /**< keep the blocks after the last index in _ltfs_lostandfound */
};

/** What a rollback is asked for. */
struct tapelib_rollback_opts {
	unsigned int generation;  /**< the index generation to go back to; not 0 */
	bool erase_history;       /**< drop the indexes after it */
	bool dry_run;             /**< find the index and write nothing */
};

/** Format the cartridge in a drive. It stays there, not mounted. */
int tapelib_volume_format(struct tapelib *tl, const char *barcode, const char *serial,
						  const struct tapelib_format_opts *opts);
/** Take the volume off the cartridge in a drive. The cartridge stays in the drive. */
int tapelib_volume_unformat(struct tapelib *tl, const char *barcode, const char *serial,
							const struct tapelib_unformat_opts *opts);
/** Check the volume of the cartridge in a drive, and repair it. */
int tapelib_volume_check(struct tapelib *tl, const char *barcode, const char *serial,
						 const struct tapelib_check_opts *opts);
/** Take the volume of the cartridge in a drive back to an earlier index. -LTFS_BAD_ARG without a generation. */
int tapelib_volume_rollback(struct tapelib *tl, const char *barcode, const char *serial,
							const struct tapelib_rollback_opts *opts);
/** List the indexes that the volume can go back to. The tree gives the list as drives/<serial>/rollback-points. */
int tapelib_volume_list_rollback_points(struct tapelib *tl, const char *barcode, const char *serial);

/**
 * Wait until no action runs on a drive.
 * @param result out: 0, or the LTFS error code of the action that ended last. May be NULL.
 * @return 0, or -LTFS_DRIVE_NOT_USED for a drive that no action was ever started on
 */
int tapelib_drive_wait(struct tapelib *tl, const char *serial, int *result);

/**
 * The tree of the library as file system operations: tapes/, drives/, a read gives JSON,
 * a rename is an action. ctx is the handle of the library.
 */
extern const struct ltfs_fsops tapelib_fsops;

#ifdef __cplusplus
}
#endif

#endif /* __tapelib_h__ */
