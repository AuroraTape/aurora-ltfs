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

#include <limits.h>
#include "libltfs/ltfs.h"
#include "libltfs/ltfs_fsops.h"
#include "libltfs/condition.h"
#include "libltfs/ltfs_check.h"
#include "libaltfschanger/changer.h"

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
 * The state of the library, of a drive and of a cartridge, as structures. The JSON texts
 * of the tree are printed from the same structures.
 *
 * A status is one value worked out from what the layers say: the first condition that
 * holds in a fixed order. It is never kept. Its upper byte is the severity.
 */
#define TAPELIB_SEV_OK        0x0100
#define TAPELIB_SEV_INFO      0x0200
#define TAPELIB_SEV_WARNING   0x0300
#define TAPELIB_SEV_DEGRADED  0x0400
#define TAPELIB_SEV_ERROR     0x0500
#define TAPELIB_SEV_MASK      0xFF00
#define TAPELIB_SEVERITY(status) ((status) & TAPELIB_SEV_MASK)

enum tapelib_library_status {
	TAPELIB_LIBRARY_AVAILABLE = TAPELIB_SEV_OK | 0x01,
	TAPELIB_LIBRARY_STOPPING  = TAPELIB_SEV_INFO | 0x01,     /**< tapelib_stop() was called */
	TAPELIB_LIBRARY_STALE     = TAPELIB_SEV_WARNING | 0x01,  /**< the tables could not be rebuilt after a change */
	TAPELIB_LIBRARY_NOT_READY = TAPELIB_SEV_ERROR | 0x01,    /**< the changer did not answer the last command */
};

enum tapelib_drive_status {
	TAPELIB_DRIVE_AVAILABLE     = TAPELIB_SEV_OK | 0x01,
	TAPELIB_DRIVE_EXCLUDED      = TAPELIB_SEV_INFO | 0x01,     /**< the library does not use it */
	TAPELIB_DRIVE_INACCESSIBLE  = TAPELIB_SEV_WARNING | 0x01,  /**< the changer cannot reach it */
	TAPELIB_DRIVE_NEED_CLEANING = TAPELIB_SEV_WARNING | 0x02,  /**< and the library has no cleaning cartridge */
	TAPELIB_DRIVE_OPEN_FAILED   = TAPELIB_SEV_ERROR | 0x01,
	TAPELIB_DRIVE_DEVICE_ERROR  = TAPELIB_SEV_ERROR | 0x02,    /**< until the drive is excluded and used again */
	TAPELIB_DRIVE_STUCK         = TAPELIB_SEV_ERROR | 0x03,    /**< a return failed and the cartridge is still there */
};

enum tapelib_tape_status {
	TAPELIB_TAPE_WRITABLE          = TAPELIB_SEV_OK | 0x01,
	TAPELIB_TAPE_WRITE_PROTECTED   = TAPELIB_SEV_OK | 0x02,
	TAPELIB_TAPE_NOT_MOUNTED_YET   = TAPELIB_SEV_OK | 0x03,       /**< nothing is known of its volume */
	TAPELIB_TAPE_NEED_FORMAT       = TAPELIB_SEV_INFO | 0x01,
	TAPELIB_TAPE_FULL              = TAPELIB_SEV_INFO | 0x02,
	TAPELIB_TAPE_METADATA_WRITABLE = TAPELIB_SEV_INFO | 0x03,     /**< almost full */
	TAPELIB_TAPE_EXCLUDED          = TAPELIB_SEV_INFO | 0x04,     /**< see the excluded reasons */
	TAPELIB_TAPE_INACCESSIBLE      = TAPELIB_SEV_WARNING | 0x01,
	TAPELIB_TAPE_DUPLICATED        = TAPELIB_SEV_WARNING | 0x02,  /**< two cartridges carry the barcode */
	TAPELIB_TAPE_READ_ERROR        = TAPELIB_SEV_DEGRADED | 0x01, /**< readable, never written again */
	TAPELIB_TAPE_WRITE_ERROR       = TAPELIB_SEV_DEGRADED | 0x02, /**< write perm on both partitions */
	TAPELIB_TAPE_WRITE_FENCED      = TAPELIB_SEV_DEGRADED | 0x03, /**< write perm on one partition */
	TAPELIB_TAPE_UNDECRYPTABLE     = TAPELIB_SEV_ERROR | 0x01,
	TAPELIB_TAPE_NEED_HBA_CHECK    = TAPELIB_SEV_ERROR | 0x02,
	TAPELIB_TAPE_NEED_RECOVERY     = TAPELIB_SEV_ERROR | 0x03,
	TAPELIB_TAPE_MOUNT_FAILED      = TAPELIB_SEV_ERROR | 0x04,
};

/** The names that the texts use: "AVAILABLE", "READ_ERROR", ... */
const char *tapelib_library_status_name(enum tapelib_library_status status);
const char *tapelib_drive_status_name(enum tapelib_drive_status status);
const char *tapelib_tape_status_name(enum tapelib_tape_status status);
/** "OK", "INFO", "WARNING", "DEGRADED" or "ERROR", of any of the three statuses */
const char *tapelib_severity_name(int status);

/** The actions on a drive */
enum tapelib_action {
	TAPELIB_ACTION_NONE,
	TAPELIB_ACTION_USE,        /**< open and reserve the drive */
	TAPELIB_ACTION_EXCLUDE,    /**< release and close it */
	TAPELIB_ACTION_MOVE,       /**< move a cartridge into the drive and load it */
	TAPELIB_ACTION_RETURN,     /**< unload the cartridge and move it back to storage */
	TAPELIB_ACTION_MOUNT,      /**< mount the volume of the cartridge, after moving it into the drive */
	TAPELIB_ACTION_UNMOUNT,    /**< unmount the volume; the cartridge stays in the drive */
	TAPELIB_ACTION_FORMAT,     /**< format the cartridge in the drive; it stays there, not mounted */
	TAPELIB_ACTION_UNFORMAT,   /**< take the volume off the cartridge in the drive; it stays there */
	TAPELIB_ACTION_CHECK,      /**< check the volume of the cartridge in the drive, and repair it */
	TAPELIB_ACTION_ROLLBACK,   /**< take the volume of the cartridge in the drive back to an earlier index */
	TAPELIB_ACTION_LIST,       /**< list the indexes that the volume of the cartridge in the drive can go back to */
	TAPELIB_ACTION_EXCHANGE,   /**< the cartridge in the drive goes back and another one takes its place */
	TAPELIB_ACTION_SERVE,      /**< not started by a call: the process that served a volume ended on its own */
};
/** "move", "mount", ...; "" for none */
const char *tapelib_action_name(enum tapelib_action action);

/**
 * The bit of an action in available_actions: what a call would be taken for at the moment
 * of the state. Of a cartridge, USE and EXCLUDE are tapelib_tape_use() and
 * tapelib_tape_exclude(). Of a drive, MOVE says that it can take a cartridge. It is a
 * hint: what a call returns is the answer.
 */
#define TAPELIB_CAN(action) (1u << (action))

/** The volume of the cartridge in a drive */
enum tapelib_volume {
	TAPELIB_VOL_NONE,
	TAPELIB_VOL_MOUNTING,
	TAPELIB_VOL_MOUNTED,    /**< a process serves it */
	TAPELIB_VOL_UNMOUNTING,
};
/** "mounting", "mounted", "unmounting"; "" for none */
const char *tapelib_volume_name(enum tapelib_volume volume);

/** How the last check, rollback or list of rollback points ended, in the drive that ran it */
struct tapelib_checked {
	enum tapelib_action action;          /**< CHECK, ROLLBACK or LIST; NONE: none ran since the library was opened */
	char tape[CHANGER_VOLTAG_MAX + 1];
	char drive[TAPE_SERIAL_LEN_MAX + 1];
	int result;                          /**< 0, or the LTFS error code, positive */
	struct ltfs_check_opts opts;         /**< what was asked */
	struct ltfs_check_result found;      /**< what libaltfs reports, without its lists (point and points are NULL) */
	bool has_point;                      /**< rollback: the index was found */
	unsigned int point_generation;
	unsigned int n_points;               /**< list: the number of indexes */
	struct ltfs_timespec finished;
};

struct tapelib_library_state {
	enum tapelib_library_status status;
	struct {
		bool stopping;
		unsigned running_actions;
		unsigned volumes;                /**< volumes that are served now */
		bool can_refresh;
	} altfs;
	struct {                             /**< from the tables of the changer layer */
		struct changer_info info;
		bool ready;
		int not_ready_reason;            /**< EDEV_*, 0 when ready */
		bool stale;
		struct ltfs_timespec inventory_time;
		size_t tapes;                    /**< with a barcode */
		size_t unlabeled;
		size_t drives;
		uint16_t storage_free;
		uint16_t storage_unusable;
		uint16_t ie_free;
	} changer;
};

struct tapelib_drive_state {
	enum tapelib_drive_status status;
	struct {
		bool used;
		char devname[PATH_MAX];          /**< "" unless used */
		enum tapelib_action action;      /**< that runs now */
		char action_tape[CHANGER_VOLTAG_MAX + 1];
		enum tapelib_action last_action; /**< that ended last; NONE: none yet */
		char last_tape[CHANGER_VOLTAG_MAX + 1];
		int last_result;                 /**< 0, or the LTFS error code, positive */
		struct ltfs_timespec last_finished;
		enum tapelib_volume volume;
		pid_t volume_pid;                /**< of the process that serves the volume, 0 for none */
		struct tapelib_checked checked;
		unsigned available_actions;      /**< TAPELIB_CAN() bits */
	} altfs;
	struct changer_drive changer;
	struct {                             /**< what the drive said of itself, and what went wrong in it */
		struct ltfs_timespec observed;   /**< tv_sec 0: never; tape_alert and cleaning_requested mean nothing then */
		uint64_t tape_alert;
		bool cleaning_requested;
		int error;                       /**< EDEV_*, positive; 0 for none */
		struct ltfs_timespec error_time;
		unsigned long read_errors;
		struct ltfs_timespec last_read_error;
	} device;
};

#define TAPELIB_EXCLUDED_UNLABELED   0x01  /**< no barcode */
#define TAPELIB_EXCLUDED_CLEANING    0x02  /**< a cleaning cartridge */
#define TAPELIB_EXCLUDED_UNSUPPORTED 0x04  /**< no drive that the library uses handles its kind */
#define TAPELIB_EXCLUDED_USER        0x08  /**< tapelib_tape_exclude() */

enum tapelib_format_id_source {
	TAPELIB_FORMAT_ID_UNKNOWN,
	TAPELIB_FORMAT_ID_BARCODE,           /**< guessed from the barcode, until a drive has loaded the cartridge */
	TAPELIB_FORMAT_ID_DRIVE,             /**< what a drive said */
};

struct tapelib_tape_state {
	enum tapelib_tape_status status;
	struct {
		enum tapelib_volume volume;
		char mountpoint[PATH_MAX];       /**< "" unless mounted */
		bool read_only;                  /**< of the mount; means nothing without a volume */
		enum tapelib_action action;      /**< that runs on the cartridge now */
		char action_drive[TAPE_SERIAL_LEN_MAX + 1];
		enum tapelib_action last_action; /**< that ended last on it; NONE: none yet */
		char last_drive[TAPE_SERIAL_LEN_MAX + 1];
		int last_result;
		struct ltfs_timespec last_finished;
		struct tapelib_checked checked;
		const char *format_id;           /**< "L8", "JE", ...; NULL when unknown. Not to be freed. */
		enum tapelib_format_id_source format_id_source;
		bool label_known;                /**< a label or the barcode in the cartridge memory was read */
		bool label_mismatch;             /**< it is of another cartridge than the barcode says */
		unsigned excluded_reasons;       /**< TAPELIB_EXCLUDED_* bits */
		unsigned available_actions;      /**< TAPELIB_CAN() bits */
	} altfs;
	struct changer_tape changer;         /**< from the tables of the changer layer */
	char drive[TAPE_SERIAL_LEN_MAX + 1]; /**< the drive that holds it, "" for none */
	struct ltfs_condition condition;     /**< the record of the cartridge: its volume and its medium */
};

/**
 * The tables of the changer layer: every cartridge and every drive, with where they are.
 * Free with changer_inventory_free(). A read: it does not ask the changer.
 */
int tapelib_inventory(struct tapelib *tl, struct changer_inventory *inv);
int tapelib_library_get(struct tapelib *tl, struct tapelib_library_state *state);
/** -LTFS_DRIVE_NOT_IN_LIBRARY for a serial number that the changer does not report */
int tapelib_drive_get(struct tapelib *tl, const char *serial, struct tapelib_drive_state *state);
/**
 * By barcode: -LTFS_BARCODE_NOT_FOUND, or -LTFS_BARCODE_AMBIGUOUS when two cartridges
 * carry it. A cartridge without a barcode is in tapelib_inventory() only.
 */
int tapelib_tape_get(struct tapelib *tl, const char *barcode, struct tapelib_tape_state *state);

/** An index that a volume can go back to */
struct tapelib_rollback_point {
	bool supported;                 /**< false: an index of a version that is not supported; no generation */
	unsigned int generation;
	struct ltfs_timespec time;      /**< when the index was last modified */
	char partition;                 /**< the partition the index is on, 'a' or 'b' */
	uint64_t block;                 /**< the block the index starts at */
	char *commit_message;           /**< NULL for none */
};

/** What the last list of rollback points in a drive found */
struct tapelib_rollback_points {
	char tape[CHANGER_VOLTAG_MAX + 1];   /**< the cartridge that was listed; "": no list ran since the library was opened */
	char drive[TAPE_SERIAL_LEN_MAX + 1];
	int result;                          /**< 0, or the LTFS error code, positive */
	struct ltfs_timespec finished;
	size_t n_points;
	struct tapelib_rollback_point *points;  /**< in the order they were found, the latest first */
};

/**
 * What the last tapelib_volume_list_rollback_points() in the drive found: a copy, to be
 * released with tapelib_rollback_points_free(). The list stays until the next one in the
 * drive. -LTFS_DRIVE_NOT_IN_LIBRARY for a serial number that the tape library does not know.
 */
int tapelib_drive_rollback_points(struct tapelib *tl, const char *serial, struct tapelib_rollback_points *points);
void tapelib_rollback_points_free(struct tapelib_rollback_points *points);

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
/**
 * Unmount the volume of the cartridge in a drive. The cartridge stays in the drive.
 * Without force, an open file or a process inside the volume refuses the unmount
 * (-LTFS_VOLUME_BUSY as the result of the action). With force, the volume goes at once:
 * what was written is on the tape with its index, and the files that were open fail from
 * then on.
 */
int tapelib_volume_unmount(struct tapelib *tl, const char *barcode, const char *serial, bool force);

/*
 * The actions on the volume of the cartridge in a drive. The cartridge is the one in the
 * drive, or the action is refused (-LTFS_TAPE_NOT_IN_DRIVE): move it there first. A
 * cartridge with a recorded read error is refused (-LTFS_TAPE_HAS_READ_ERRORS), and so is
 * one that the drive only reads (-LTFS_DRIVE_READS_ONLY). opts may be NULL for the
 * defaults, except for a rollback.
 */

/** What a format is asked for. All zero: the defaults. */
struct tapelib_format_opts {
	const char *volume_name;  /**< NULL for none; less than 256 bytes, or -LTFS_BAD_VOLNAME */
	const char *rules;        /**< data placement rules, NULL for none; less than 512 bytes, or -LTFS_BAD_RULES */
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
/** Take the volume of the cartridge in a drive back to an earlier index. -LTFS_GEN_NEEDED without a generation. */
int tapelib_volume_rollback(struct tapelib *tl, const char *barcode, const char *serial,
							const struct tapelib_rollback_opts *opts);
/**
 * List the indexes that the volume can go back to. tapelib_drive_rollback_points() gives
 * the list, and the tree gives it as drives/<serial>/rollback-points.
 */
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
