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
** FILE NAME:       libaltfschanger/tapelib_internal.h
**
** DESCRIPTION:     What the files of the tape library share (tapelib*.c). Nothing here is for
**                  a front end: that is tapelib.h.
**
*************************************************************************************
*/

#ifndef __tapelib_internal_h__
#define __tapelib_internal_h__

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <time.h>
#include <unistd.h>
#include <pthread.h>
#include <signal.h>
#include <dirent.h>
#include <malloc.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <limits.h>
#include "libltfs/ltfs_fuse_version.h"
#include <fuse.h>
#include "libltfs/ltfs.h"
#include "libltfs/ltfs_fsops.h"
#include "libltfs/ltfslogging.h"
#include "libltfs/ltfs_error.h"
#include "libltfs/ltfs_internal.h"
#include "libltfs/tape.h"
#include "libltfs/kmi.h"
#include "libltfs/condition.h"
#include "libltfs/ltfs_check.h"
#include "libltfs/index_criteria.h"
#include "libaltfschanger/changer.h"
#include "libaltfschanger/tapelib.h"

#define UNLABELED "unlabeled"

#define LIBRARY   "tape-library"

#define LIST      "list"

#define STATUS    "status"

#define MOUNT     "mount"       /* drives/<serial>/mount: the target of the rename that mounts */

#define UNMOUNT   "unmount"

#define FORMAT    "format"      /* drives/<serial>/format: a write formats the cartridge in the drive */

#define UNFORMAT  "unformat"    /* drives/<serial>/unformat: a write takes the volume off the cartridge */

#define CHECK     "check"       /* drives/<serial>/check: a write checks its volume, and repairs it */

#define ROLLBACK  "rollback"    /* drives/<serial>/rollback: a write takes its volume back to an index */

#define POINTS    "rollback-points" /* drives/<serial>/rollback-points: the indexes that the last list found */

#define REFRESH   "refresh"     /* tape-library/refresh: the target of the rename that reads the library again */

/* Seconds the file system of a volume is waited for after the fork */
#define MOUNT_WAIT 60

enum node {
	NODE_NONE,
	/* directories */
	NODE_ROOT,
	NODE_TAPES,             /* tapes */
	NODE_DRIVES,            /* drives */
	NODE_DRIVE_DIR,         /* drives/<serial> */
	NODE_IE,                /* ie-slot */
	NODE_EXCLUDED,          /* excluded */
	NODE_EXCLUDED_TAPES,    /* excluded/tapes */
	NODE_EXCLUDED_DRIVES,   /* excluded/drives */
	NODE_LIBRARY,           /* tape-library */
	NODE_VOLUME,            /* <BARCODE>: where the volume of a mounted cartridge goes */
	/* files */
	NODE_LIBRARY_STATUS,    /* tape-library/status */
	NODE_LIBRARY_REFRESH,   /* tape-library/refresh: no file, the target of a rename */
	NODE_TAPES_LIST,        /* tapes/list */
	NODE_TAPE,              /* tapes/<BARCODE> */
	NODE_DRIVES_LIST,       /* drives/list */
	NODE_DRIVE_STATUS,      /* drives/<serial>/status */
	NODE_DRIVE_FORMAT,      /* drives/<serial>/format: written, not read */
	NODE_DRIVE_UNFORMAT,    /* drives/<serial>/unformat: written, not read */
	NODE_DRIVE_CHECK,       /* drives/<serial>/check: written, not read */
	NODE_DRIVE_ROLLBACK,    /* drives/<serial>/rollback: written, not read */
	NODE_DRIVE_POINTS,      /* drives/<serial>/rollback-points */
	NODE_DRIVE_TAPE,        /* drives/<serial>/<BARCODE> */
	NODE_IE_TAPE,           /* ie-slot/<BARCODE> */
	NODE_EXCLUDED_TAPES_LIST,   /* excluded/tapes/list */
	NODE_EXCLUDED_TAPE,         /* excluded/tapes/unlabeled<n> */
	NODE_EXCLUDED_DRIVES_LIST,  /* excluded/drives/list */
	NODE_EXCLUDED_DRIVE,        /* excluded/drives/<serial> */
	/* neither */
	NODE_VOLUME_INSIDE,         /* <BARCODE>/...: seen only while no volume is mounted on top */
};

#define IS_DIR(node) ((node) >= NODE_ROOT && (node) <= NODE_VOLUME)

/* A path taken apart: up to three components */
struct where {
	enum node node;
	char drive[TAPE_SERIAL_LEN_MAX + 1];    /* <serial> of the path, if it has one */
	char tape[CHANGER_VOLTAG_MAX + 16];     /* <BARCODE> or unlabeled<n> of the path, if it has one */
};

/* What a request to format says, named as the options of mkaltfs are */
struct format_opts {
	char volume_name[256];    /* "" for none */
	char rules[512];          /* data placement rules, "" for none */
	unsigned long blocksize;  /* 0: the default, or what the drive can take when that is less */
	int density;              /* 0: what the drive writes by default */
	bool force;               /* also over a volume that is there */
	bool no_compression;
	bool keep_capacity;
	bool destructive;         /* FORMAT MEDIUM in its destructive form, for the format and the unformat */
	bool long_wipe;           /* unformat: a long erase of the whole tape after it */
};

/* The files of a drive that take requests */
#define IS_REQUEST(node) ((node) == NODE_DRIVE_FORMAT || (node) == NODE_DRIVE_UNFORMAT || \
						  (node) == NODE_DRIVE_CHECK || (node) == NODE_DRIVE_ROLLBACK)

/* What a request to check or to roll back says, named as the options of altfsck are */
struct check_opts {
	bool deep_recovery;       /* check: recover a missing EOD */
	bool full_recovery;       /* check: keep the blocks after the last index in _ltfs_lostandfound */
	unsigned int generation;  /* rollback: the index generation to go back to */
	bool erase_history;       /* rollback: drop the indexes after it */
	bool dry_run;             /* rollback: find the index and write nothing */
	bool list;                /* rollback: list the indexes to go back to, and change nothing */
};

/* The operations on a drive */
enum action {
	ACTION_NONE,
	ACTION_USE,        /* open and reserve the drive */
	ACTION_EXCLUDE,    /* release and close it */
	ACTION_MOVE,       /* move a cartridge into the drive and load it */
	ACTION_RETURN,     /* unload the cartridge and move it back to storage */
	ACTION_MOUNT,      /* mount the volume of the cartridge, after moving it into the drive */
	ACTION_UNMOUNT,    /* unmount the volume; the cartridge stays in the drive */
	ACTION_FORMAT,     /* format the cartridge in the drive; it stays there, not mounted */
	ACTION_UNFORMAT,   /* take the volume off the cartridge in the drive; it stays there */
	ACTION_CHECK,      /* check the volume of the cartridge in the drive, and repair it */
	ACTION_ROLLBACK,   /* take the volume of the cartridge in the drive back to an earlier index */
	ACTION_LIST,       /* list the indexes that the volume of the cartridge in the drive can go back to */
	ACTION_EXCHANGE,   /* the cartridge in the drive goes back and another one takes its place */
	ACTION_SERVE,      /* not started by a request: the child that served a volume ended on its own */
};

/* The volume of the cartridge in a drive */
enum volume {
	VOL_NONE,
	VOL_MOUNTING,   /* <BARCODE> is in the root, and ENXIO is all there is inside */
	VOL_MOUNTED,    /* the child serves it */
	VOL_UNMOUNTING,
};

/* A drive this mount uses, or was asked to use */
struct drive {
	struct drive *next;
	struct tapelib *tl;       /* the library of the drive: a thread is given the drive only */
	char serial[TAPE_SERIAL_LEN_MAX + 1];
	bool used;                /* open and reserved by this mount */
	enum action action;             /* the operation that runs on the drive */
	char action_tape[CHANGER_VOLTAG_MAX + 1];  /* the cartridge of action, "" when it has none */
	char action_other[CHANGER_VOLTAG_MAX + 1]; /* the second cartridge of an exchange: the one that
	                                         * comes, and the one that went once it is done */
	enum action last_action;        /* the operation that ended last */
	char last_tape[CHANGER_VOLTAG_MAX + 1]; /* the cartridge of last_action */
	char last_other[CHANGER_VOLTAG_MAX + 1]; /* the second cartridge of last_action */
	int last_result;          /* 0, or the LTFS error code of last_action */
	struct ltfs_timespec last_finished;
	char *devname;            /* what the tape backend opened */
	struct ltfs_volume *vol;  /* holds the open device */

	enum volume volume;       /* the volume of the cartridge in the drive */
	bool vol_read_only;       /* it is mounted read-only */
	char vol_tape[CHANGER_VOLTAG_MAX + 1];  /* its barcode, "" without a volume */
	pid_t child;              /* the process that serves the volume, 0 when there is none */
	int child_status;         /* wait status of the last child */
	void *mount;              /* what the front end keeps for the volumes of this drive */

	struct format_opts format;   /* of the format that runs or is about to */
	struct check_opts check;     /* of the check or the rollback that runs or is about to */

	/* How the last check or rollback in this drive ended */
	struct {
		enum action action;         /* ACTION_NONE: there was none */
		char tape[CHANGER_VOLTAG_MAX + 1];
		int code;             /* 0, or the libaltfs error */
		struct ltfs_check_opts opts;
		struct ltfs_check_result result;   /* without its lists */
		bool has_point;
		unsigned int point_generation;
		unsigned int n_points;
		struct ltfs_timespec finished;
	} checked;
	char *points;   /* the text of rollback-points: what the last list found */

	/* A request (a rename) said whether the drive is used. It is kept, and stands over
	 * -o drives in every later life of the mount. */
	bool decided;
	bool wanted;

	/* What the drive said of itself when this process asked it last */
	struct ltfs_timespec dev_observed;
	uint64_t dev_alert;       /* TapeAlert flags, flag 1 in the lowest bit */
	int dev_error;            /* device error code of an operation, until the drive is opened again */
	struct ltfs_timespec dev_error_time;
	unsigned dev_read_errors; /* reads in it that ended with a medium error */
	struct ltfs_timespec dev_last_read_error;
};

/* TapeAlert flags 20 (clean now) and 21 (clean periodic): the drive asks for cleaning */
#define ALERT_CLEAN  ((1ULL << 19) | (1ULL << 20))

/*
 * What this mount decided about a cartridge. There is a record from the first time the
 * cartridge is looked at.
 */
struct tape_rec {
	struct tape_rec *next;
	char barcode[CHANGER_VOLTAG_MAX + 1];
	bool unsupported;   /* no drive that this mount uses can handle a cartridge of its kind */
	bool by_drive;      /* judged from what a drive said of it, not from its barcode */
	unsigned char cart_type, density;   /* what a drive of this mount said, 0 until one did */
};

/* A cartridge that a request took out of use: by its barcode, in the library or not */
struct tape_out {
	struct tape_out *next;
	char barcode[CHANGER_VOLTAG_MAX + 1];
};

#define TAPE_BUCKETS 1024

/* The text of one read, made when the file is opened */
struct text {
	char *buf;
	size_t len, size;
	bool failed;
	bool request;   /* the handle of a file that takes requests: buf is the serial of its drive */
	int node;       /* which of those files */
	bool dir;       /* the handle of a directory */
	struct where w; /* of a directory: which one */
};

/*
 * The texts are JSON: one object on one line for a cartridge or a drive, and a list is one
 * such line for each of its members (JSON Lines). A key is always there; a value that does
 * not exist is null. The layers of an object are named after where the values come from:
 * "altfs" for what this mount keeps, "changer" for what the changer reported. "status" and
 * "severity" lead: the overall status, worked out from the layers.
 */
#define TEXT_SCHEMA 1

/*
 * The overall status: one value worked out from what the layers say, the first condition
 * that holds in a fixed order. It is never kept: every text works it out again.
 */
struct overall {
	const char *status;
	const char *severity;
};

#define SEV_OK       "OK"

#define SEV_INFO     "INFO"

#define SEV_WARNING  "WARNING"

#define SEV_DEGRADED "DEGRADED"

#define SEV_ERROR    "ERROR"

/* A library that is open: the handle that tapelib_open() gives */
struct tapelib {
	struct changer *ch;
	uid_t owner;
	struct tape_ops *tape_ops;
	struct fuse_args tape_args;   /* the options as given, for the tape backend of each drive */
	struct tapelib_host host;     /* the front end: it serves the volumes */
	bool read_only;               /* every volume is mounted read-only */
	char *mountpoint;             /* where the front end shows the tree, NULL when nowhere */
	struct drive *drives;         /* under lock */
	struct tape_rec *tapes[TAPE_BUCKETS];  /* under lock, by barcode */
	struct tape_out *tapes_out;   /* under lock */
	char *state_dir;              /* what is known of this library and must not be lost */
	char *cache_dir;              /* for the index cache of its volumes, when the front end asked */
	char serial[64];              /* of the library */
	void *layer_messages;
	unsigned actions;                /* operations that run now, under lock */
	unsigned action_changes;         /* counts the starts and the ends of operations, under lock */
	pthread_cond_t action_cond;      /* an operation ended */
	unsigned children;            /* processes that serve a volume, under lock */
	pthread_cond_t child_cond;    /* one of them ended */

	bool stop;
	pthread_mutex_t lock;
	pthread_mutex_t request_lock; /* from the options of a request to the start of its action */
	pthread_mutex_t sum_lock;     /* one sum of the capacity at a time */
	pthread_mutex_t sweep_lock;   /* one sweep of the records at a time */
	pthread_mutex_t save_lock;    /* one write of the decisions at a time */
};

/* tapelib.c */
struct drive *tl_drive_record(struct tapelib *tl, const char *serial, bool create);
bool tl_drive_snapshot(struct tapelib *tl, const char *serial, struct drive *out, char *devname, size_t size);
bool tl_drive_is_used(struct tapelib *tl, const char *serial);
enum volume tl_volume_mode_of(struct tapelib *tl, const char *barcode, char *serial, size_t size, bool *read_only);
enum volume tl_volume_of(struct tapelib *tl, const char *barcode, char *serial, size_t size);
int tl_library_refresh(struct tapelib *tl);

/* tapelib_fsops.c */
long tl_unlabeled_number(const char *name);
const char *tl_drive_of(const struct changer_tape *tape, const struct changer_inventory *inv);

#endif /* __tapelib_internal_h__ */
