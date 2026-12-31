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
** FILE NAME:       library.c
**
** DESCRIPTION:     Library mount (altfs -o devname=<medium changer>): the file system of a tape
**                  library.
**
**                    tapes/list            every cartridge this mount uses, one per line
**                    tapes/<BARCODE>       one file per cartridge, wherever it is
**                    drives/list           every drive this mount uses, one per line
**                    drives/<serial>/      one directory per drive
**                      status              the drive
**                      <BARCODE>           the cartridge in the drive: tapes/<BARCODE> again
**                    ie-slot/<BARCODE>     the cartridges in the import/export station
**                    excluded/tapes/       cartridges this mount does not use: list, and
**                                          unlabeled<n> for those without a barcode
**                    excluded/drives/      drives this mount does not use: list, <serial>
**
**                  tapes/ and drives/ always show everything this mount uses, so that one
**                  listing is the whole picture. The directory of a drive and ie-slot/ show
**                  the same cartridges again, by where they are.
**
**                  A read returns JSON made from the tables of the changer layer and of this
**                  mount: one object on one line for a cartridge or a drive, and one such
**                  line per member for a list. A read never sends a command to the changer,
**                  and nothing but an explicit operation moves a cartridge.
**
**                  An operation is a rename. The call checks the request and returns; the
**                  work is done by a thread of its own, and how it ended is read from the
**                  object:
**
**                    mv excluded/drives/<serial> drives/     use the drive: open and reserve it
**                    mv drives/<serial> excluded/drives/     stop using it: release and close it
**                    mv tapes/<BARCODE> drives/<serial>/     move the cartridge into the drive
**                    mv drives/<serial>/<BARCODE> tapes/     move it back to storage (after
**                                                            the unmount, if it is mounted)
**                    mv tapes/<BARCODE> drives/<serial>/mount            mount the volume
**                    mv drives/<serial>/<BARCODE> drives/<serial>/mount  (moving it first, if
**                                                                        it is in storage)
**                    mv drives/<serial>/<BARCODE> drives/<serial>/unmount
**
**                  A mounted volume is the directory <BARCODE> in the root. This process
**                  mounts the volume in memory (ltfs_mount()) and forks; the child serves it
**                  as a file system of its own on top of that directory, the way altfs
**                  serves a single drive. What fails at the mount fails here, with its error
**                  code; the child is only told to stop (by the unmount of its file system).
**
*************************************************************************************
*/

#ifndef __linux__

/*
 * The mount of a tape library is for Linux: it finds its volumes in /proc, and the process of
 * a volume mounts on top of a directory of this file system. Elsewhere no device is the
 * medium changer of a library, and altfs mounts the single drive it is given.
 */
#include "ltfs_fuse.h"

int library_probe(struct ltfs_fuse_data *priv)
{
	(void) priv;
	return 0;
}

int library_main(struct fuse_args *args, struct ltfs_fuse_data *priv)
{
	(void) args;
	(void) priv;
	return 1;
}

#else /* __linux__ */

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
#include <spawn.h>
#include <dirent.h>
#include <malloc.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/statvfs.h>
#include <limits.h>

#include "ltfs_fuse.h"
#include "libltfs/ltfs.h"
#include "libltfs/ltfs_internal.h"
#include "libltfs/tape.h"
#include "libltfs/kmi.h"
#include "libltfs/plugin.h"
#include "libltfs/config_file.h"
#include "libltfs/condition.h"
#include "libltfs/ltfs_check.h"
#include "libltfs/index_criteria.h"
#include "libaltfschanger/changer.h"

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

extern char **environ;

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
enum job {
	JOB_NONE,
	JOB_USE,        /* open and reserve the drive */
	JOB_EXCLUDE,    /* release and close it */
	JOB_MOVE,       /* move a cartridge into the drive and load it */
	JOB_RETURN,     /* unload the cartridge and move it back to storage */
	JOB_MOUNT,      /* mount the volume of the cartridge, after moving it into the drive */
	JOB_UNMOUNT,    /* unmount the volume; the cartridge stays in the drive */
	JOB_FORMAT,     /* format the cartridge in the drive; it stays there, not mounted */
	JOB_UNFORMAT,   /* take the volume off the cartridge in the drive; it stays there */
	JOB_CHECK,      /* check the volume of the cartridge in the drive, and repair it */
	JOB_ROLLBACK,   /* take the volume of the cartridge in the drive back to an earlier index */
	JOB_LIST,       /* list the indexes that the volume of the cartridge in the drive can go back to */
	JOB_EXCHANGE,   /* the cartridge in the drive goes back and another one takes its place */
	JOB_SERVE,      /* not started by a request: the child that served a volume ended on its own */
};

/* The volume of the cartridge in a drive */
enum volume {
	VOL_NONE,
	VOL_MOUNTING,   /* <BARCODE> is in the root, and ENXIO is all there is inside */
	VOL_MOUNTED,    /* the child serves it */
	VOL_UNMOUNTING,
};

static const char *volume_name(enum volume volume)
{
	switch (volume) {
		case VOL_MOUNTING:   return "mounting";
		case VOL_MOUNTED:    return "mounted";
		case VOL_UNMOUNTING: return "unmounting";
		default:             return "";
	}
}

static const char *job_name(enum job job)
{
	switch (job) {
		case JOB_USE:     return "use";
		case JOB_EXCLUDE: return "exclude";
		case JOB_MOVE:    return "move";
		case JOB_RETURN:  return "return";
		case JOB_MOUNT:   return "mount";
		case JOB_UNMOUNT: return "unmount";
		case JOB_FORMAT:  return "format";
		case JOB_UNFORMAT: return "unformat";
		case JOB_CHECK:   return "check";
		case JOB_ROLLBACK: return "rollback";
		case JOB_LIST:     return "list";
		case JOB_EXCHANGE: return "exchange";
		case JOB_SERVE:   return "serve";
		default:          return "";
	}
}

/* A drive this mount uses, or was asked to use */
struct drive {
	struct drive *next;
	char serial[TAPE_SERIAL_LEN_MAX + 1];
	bool used;                /* open and reserved by this mount */
	enum job job;             /* the operation that runs on the drive */
	char job_tape[CHANGER_VOLTAG_MAX + 1];  /* the cartridge of job, "" when it has none */
	char job_other[CHANGER_VOLTAG_MAX + 1]; /* the second cartridge of an exchange: the one that
	                                         * comes, and the one that went once it is done */
	enum job last_job;        /* the operation that ended last */
	char last_tape[CHANGER_VOLTAG_MAX + 1]; /* the cartridge of last_job */
	char last_other[CHANGER_VOLTAG_MAX + 1]; /* the second cartridge of last_job */
	int last_result;          /* 0, or the LTFS error code of last_job */
	struct ltfs_timespec last_finished;
	char *devname;            /* what the tape backend opened */
	struct ltfs_volume *vol;  /* holds the open device */

	enum volume volume;       /* the volume of the cartridge in the drive */
	bool vol_read_only;       /* it is mounted read-only */
	char vol_tape[CHANGER_VOLTAG_MAX + 1];  /* its barcode, "" without a volume */
	pid_t child;              /* the process that serves the volume, 0 when there is none */
	int child_status;         /* wait status of the last child */
	struct ltfs_fuse_data vpriv;  /* the options of the mount, for the volumes of this drive */
	bool vpriv_ready;

	struct format_opts format;   /* of the format that runs or is about to */
	struct check_opts check;     /* of the check or the rollback that runs or is about to */

	/* How the last check or rollback in this drive ended */
	struct {
		enum job job;         /* JOB_NONE: there was none */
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

static struct {
	struct changer *ch;
	uid_t owner;
	gid_t group;
	struct tape_ops *tape_ops;
	struct fuse_args tape_args;   /* the options as given, for the tape backend of each drive */
	struct ltfs_fuse_data *priv;  /* the options of the command */
	struct fuse_args vol_args;    /* the options as given, without the mount point: for the volumes */
	char *mountpoint;
	struct drive *drives;         /* under lock */
	struct tape_rec *tapes[TAPE_BUCKETS];  /* under lock, by barcode */
	struct tape_out *tapes_out;   /* under lock */
	char *state_dir;              /* what is known of this library and must not be lost */
	char *cache_dir;              /* the index cache of its volumes, when no option named one */
	unsigned jobs;                /* operations that run now, under lock */
	unsigned job_changes;         /* counts the starts and the ends of operations, under lock */
	pthread_cond_t job_cond;      /* an operation ended */
	unsigned children;            /* processes that serve a volume, under lock */
	pthread_cond_t child_cond;    /* one of them ended */

	bool stop;
	pthread_mutex_t lock;
} lib = {
	.lock = PTHREAD_MUTEX_INITIALIZER,
	.job_cond = PTHREAD_COND_INITIALIZER,
	.child_cond = PTHREAD_COND_INITIALIZER,
};

static void drive_observe(struct drive *d, int result);
static void drives_records_read(void);
static void drive_record_read(const char *serial);
static bool drive_condition_path(const char *serial, char *path, size_t size);
static void records_sweep(void);
static void decisions_save(void);
static int library_refresh(void);

/* The text of one read, made when the file is opened */
struct text {
	char *buf;
	size_t len, size;
	bool failed;
	bool request;   /* the handle of a file that takes requests: buf is the serial of its drive */
	int node;       /* which of those files */
};

static void text_add(struct text *t, const char *fmt, ...)
{
	va_list ap;
	int n;

	if (t->failed)
		return;

	for (;;) {
		va_start(ap, fmt);
		n = vsnprintf(t->buf ? t->buf + t->len : NULL, t->buf ? t->size - t->len : (size_t) 0, fmt, ap);
		va_end(ap);
		if (n < 0) {
			t->failed = true;
			return;
		}
		if (t->buf && (size_t) n < t->size - t->len) {
			t->len += n;
			return;
		}
		t->size = (t->size ? t->size * 2 : (size_t) 512) + (size_t) n;
		t->buf = realloc(t->buf, t->size);
		if (! t->buf) {
			t->failed = true;
			return;
		}
	}
}

/*
 * The texts are JSON: one object on one line for a cartridge or a drive, and a list is one
 * such line for each of its members (JSON Lines). A key is always there; a value that does
 * not exist is null. The layers of an object are named after where the values come from:
 * "altfs" for what this mount keeps, "changer" for what the changer reported. "status" and
 * "severity" lead: the overall status, worked out from the layers.
 */
#define TEXT_SCHEMA 1

/* The comma before a member, unless it is the first one of its object or of the line */
static void json_sep(struct text *t)
{
	if (t->buf && t->len && t->buf[t->len - 1] != '{' && t->buf[t->len - 1] != '\n')
		text_add(t, ",");
}

static void json_key(struct text *t, const char *key)
{
	json_sep(t);
	if (key)
		text_add(t, "\"%s\":", key);
}

static void json_open(struct text *t, const char *key)
{
	json_key(t, key);
	text_add(t, "{");
}

static void json_close(struct text *t)
{
	text_add(t, "}");
}

/* An empty string is no value */
static void json_str(struct text *t, const char *key, const char *value)
{
	const unsigned char *c;

	json_key(t, key);
	if (! value || ! value[0]) {
		text_add(t, "null");
		return;
	}
	text_add(t, "\"");
	for (c = (const unsigned char *) value; *c; c++) {
		if (*c == '"' || *c == '\\')
			text_add(t, "\\%c", *c);
		else if (*c < 0x20)
			text_add(t, "\\u%04x", *c);
		else
			text_add(t, "%c", *c);
	}
	text_add(t, "\"");
}

/* An array of names; the ones that are NULL are left out */
static void json_names(struct text *t, const char *key, const char *const *names, size_t n)
{
	size_t i;

	json_key(t, key);
	text_add(t, "[");
	for (i = 0; i < n; i++) {
		if (! names[i])
			continue;
		if (t->buf && t->len && t->buf[t->len - 1] != '[')
			text_add(t, ",");
		text_add(t, "\"%s\"", names[i]);
	}
	text_add(t, "]");
}

static void json_int(struct text *t, const char *key, long long value)
{
	json_key(t, key);
	text_add(t, "%lld", value);
}

static void json_null(struct text *t, const char *key)
{
	json_key(t, key);
	text_add(t, "null");
}

static void json_bool(struct text *t, const char *key, bool value)
{
	json_key(t, key);
	text_add(t, value ? "true" : "false");
}

static void json_time(struct text *t, const char *key, const struct ltfs_timespec *ts)
{
	char when[32] = "";
	struct tm tm;

	if (ts->tv_sec && ltfs_gmtime(&ts->tv_sec, &tm))
		strftime(when, sizeof(when), "%Y-%m-%dT%H:%M:%SZ", &tm);
	json_str(t, key, when);
}

/* ASC/ASCQ of an element that reported an exception */
static void json_exception(struct text *t, bool exception, uint8_t asc, uint8_t ascq)
{
	char code[8];

	snprintf(code, sizeof(code), "%02X/%02X", asc, ascq);
	json_str(t, "exception", exception ? code : NULL);
}

static const char *where_name(enum changer_element_type type)
{
	switch (type) {
		case CHANGER_ELEMENT_STORAGE:       return "storage";
		case CHANGER_ELEMENT_IMPORT_EXPORT: return "ie";
		case CHANGER_ELEMENT_DATA_TRANSFER: return "drive";
		default:                            return "unknown";
	}
}

/* The record of a drive. Call with the lock held. */
static struct drive *drive_record(const char *serial, bool create)
{
	struct drive *d;

	for (d = lib.drives; d; d = d->next)
		if (! strcmp(d->serial, serial))
			return d;
	if (! create || strlen(serial) >= sizeof(d->serial))
		return NULL;
	d = calloc(1, sizeof(*d));
	if (! d)
		return NULL;
	strcpy(d->serial, serial);
	d->next = lib.drives;
	lib.drives = d;
	return d;
}

/* A copy of the record to make text from. false when the drive was never touched. */
static bool drive_snapshot(const char *serial, struct drive *out, char *devname, size_t size)
{
	struct drive *d;

	memset(out, 0, sizeof(*out));
	devname[0] = '\0';
	pthread_mutex_lock(&lib.lock);
	d = drive_record(serial, false);
	if (d) {
		*out = *d;
		if (d->used && d->devname)
			snprintf(devname, size, "%s", d->devname);
	}
	pthread_mutex_unlock(&lib.lock);
	out->next = NULL;
	out->devname = NULL;
	out->vol = NULL;
	out->points = NULL;
	return d != NULL;
}

/* Does this mount use the drive? */
static bool drive_is_used(const char *serial)
{
	struct drive *d;
	bool used;

	pthread_mutex_lock(&lib.lock);
	d = drive_record(serial, false);
	used = d && d->used;
	pthread_mutex_unlock(&lib.lock);
	return used;
}

static int copy_args(const struct fuse_args *from, struct fuse_args *to)
{
	int i;

	memset(to, 0, sizeof(*to));
	for (i = 0; i < from->argc; i++) {
		if (fuse_opt_add_arg(to, from->argv[i]) < 0) {
			fuse_opt_free_args(to);
			return -LTFS_NO_MEMORY;
		}
	}
	return 0;
}

/*
 * Open the drive and reserve it. The cartridge that may be in it is not touched.
 * The caller owns the record: its job is set, or no thread runs yet.
 */
static int drive_open(struct drive *d)
{
	struct ltfs_volume *vol = NULL;
	struct tc_drive_info info;
	struct fuse_args args;
	char *devname;
	int ret;

	ret = ltfs_volume_alloc("altfs", &vol);
	if (ret < 0)
		goto out;
	/*
	 * By serial number, never by a device name: a drive can have more than one path, and
	 * the tape backend picks one (the HBA and port with the fewest open drives, not
	 * reserved by another host) and moves to another one when the path is lost.
	 */
	ret = ltfs_device_open(d->serial, lib.tape_ops, vol);
	if (ret < 0)
		goto out;

	/* Every drive gets the options that were given to the mount */
	ret = copy_args(&lib.tape_args, &args);
	if (ret == 0) {
		ret = ltfs_parse_tape_backend_opts(&args, vol);
		fuse_opt_free_args(&args);
	}
	if (ret < 0) {
		ltfs_device_close(vol);
		goto out;
	}

	/* The path the backend took, for the text of the drive */
	memset(&info, 0, sizeof(info));
	if (tape_get_info(vol->device, &info) < 0)
		info.name[0] = '\0';
	devname = strdup(info.name);

	pthread_mutex_lock(&lib.lock);
	free(d->devname);
	d->devname = devname;
	d->vol = vol;
	pthread_mutex_unlock(&lib.lock);
	ltfsmsg(AFS0173I, d->serial, info.name);
	return 0;

out:
	if (vol)
		ltfs_volume_free(&vol);
	ltfsmsg(AFS0174W, d->serial, ret);
	return ret;
}

/* Release the drive and close it. The cartridge that may be in it stays there. */
static int drive_close(struct drive *d)
{
	struct ltfs_volume *vol;

	pthread_mutex_lock(&lib.lock);
	vol = d->vol;
	d->vol = NULL;
	pthread_mutex_unlock(&lib.lock);

	if (vol) {
		ltfs_device_close(vol);
		ltfs_volume_free(&vol);
		ltfsmsg(AFS0175I, d->serial);
	}
	return 0;
}

/*
 * Move the cartridge into the drive. The layer checks the barcode of what arrived. The
 * drive is not told to load it; that is left to the mount.
 */
static void parent_forget_volume(struct ltfs_volume *vol);
static bool condition_path(const char *barcode, char *path, size_t size);
static bool tape_judge_again(const char *barcode, struct ltfs_volume *vol);

/*
 * The drive loads the cartridge that the changer put into it, and says what it is.
 *
 * The move of the changer is over when the cartridge is in the drive. The drive may then
 * load it by itself, as it does with a cartridge put in by hand, and may not. A LOAD that
 * arrives in the middle of that returns when the load is over, so the LOAD is sent in
 * every case and waited for: after it the drive has an answer.
 *
 * @return 0, -LTFS_UNSUPPORTED_MEDIUM for a cartridge no drive of this mount can handle,
 *         which is back in its slot then, or the error of the load
 */
static int tape_load(struct drive *d)
{
	struct ltfs_condition cond;
	char record[PATH_MAX];
	bool recorded;
	int ret, back;

	recorded = condition_path(d->job_tape, record, sizeof(record));
	if (recorded) {
		ltfs_set_condition_file(record, d->vol);
		if (drive_condition_path(d->serial, record, sizeof(record)))
			ltfs_set_drive_condition_file(record, d->vol);
	}
	ret = ltfs_load_tape(d->vol);
	if (recorded) {
		condition_loaded(d->vol);
		parent_forget_volume(d->vol);
		/* The cartridge says in its memory under which barcode it was formatted. Another
		 * one than the changer reads is told and shown, and stops nothing: the label on
		 * the outside may have been replaced. */
		if (condition_path(d->job_tape, record, sizeof(record)) && ltfs_condition_read(record, &cond) == 0 &&
			cond.media_observed.tv_sec && cond.mam_barcode[0] && strncmp(cond.mam_barcode, d->job_tape, 6))
			ltfsmsg(AFS0201W, d->serial, d->job_tape, cond.mam_barcode);
	}
	if (tape_judge_again(d->job_tape, d->vol)) {
		ltfs_release_medium(d->vol);
		back = changer_return(lib.ch, d->serial);
		if (back < 0)
			ltfsmsg(AFS0181W, d->job_tape, d->serial, back);
		else
			ltfsmsg(AFS0180I, d->job_tape, d->serial);
		return -LTFS_UNSUPPORTED_MEDIUM;
	}
	return ret;
}

static int tape_move(struct drive *d)
{
	int ret;

	ret = changer_load(lib.ch, d->job_tape, d->serial);
	if (ret < 0) {
		ltfsmsg(AFS0179W, d->job_tape, d->serial, ret);
		return ret;
	}
	ltfsmsg(AFS0178I, d->job_tape, d->serial);
	return tape_load(d);
}

static int tape_unmount(struct drive *d);

/* Unmount the volume if there is one, unload the cartridge and move it to where it came
 * from, or to a free slot */
static int tape_return(struct drive *d)
{
	bool mounted;
	int ret;

	pthread_mutex_lock(&lib.lock);
	mounted = d->volume != VOL_NONE;
	pthread_mutex_unlock(&lib.lock);
	if (mounted) {
		ret = tape_unmount(d);
		if (ret < 0)
			return ret;
	}

	ret = ltfs_release_medium(d->vol);
	if (ret == 0)
		ret = changer_return(lib.ch, d->serial);
	if (ret < 0)
		ltfsmsg(AFS0181W, d->job_tape, d->serial, ret);
	else
		ltfsmsg(AFS0180I, d->job_tape, d->serial);
	return ret;
}

/* Is a file system mounted on the path? From the table of the kernel: a stat() of the
 * directory would come back to this process as a request. */
static bool is_mounted(const char *path)
{
	FILE *f = fopen("/proc/self/mountinfo", "r");
	char line[PATH_MAX + 256], mnt[PATH_MAX];
	bool found = false;

	if (! f)
		return false;
	while (! found && fgets(line, sizeof(line), f))
		found = sscanf(line, "%*d %*d %*s %*s %4095s", mnt) == 1 && ! strcmp(mnt, path);
	fclose(f);
	return found;
}

/* fusermount -u [-z] <path>. @return true when it ended with 0 */
static bool run_fusermount(const char *path, bool lazy)
{
	char *argv[] = { "fusermount", "-u", lazy ? "-z" : (char *) path, lazy ? (char *) path : NULL, NULL };
	int status = 0;
	pid_t pid;

	if (posix_spawnp(&pid, "fusermount", NULL, NULL, argv, environ) != 0)
		return false;
	while (waitpid(pid, &status, 0) < 0)
		if (errno != EINTR)
			return false;
	return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

/* The child must not hold the FUSE connection of the parent: the file system of the
 * library would stay connected after the parent is gone. */
static void child_close_fuse(void)
{
	DIR *dir = opendir("/proc/self/fd");
	char link[64], target[64];
	struct dirent *e;
	ssize_t len;
	int fd;

	if (! dir)
		return;
	while ((e = readdir(dir))) {
		fd = atoi(e->d_name);
		if (fd <= 2 || fd == dirfd(dir))
			continue;
		snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
		len = readlink(link, target, sizeof(target) - 1);
		if (len <= 0)
			continue;
		target[len] = '\0';
		if (! strcmp(target, "/dev/fuse"))
			close(fd);
	}
	closedir(dir);
}

/*
 * In the child: the volume it serves. A signal that ends the child only ends the loop of
 * FUSE, and the index is written on the way out. libfuse would do the same with its own
 * handlers, but it takes them away before the unmount writes the index, and a signal
 * that arrives then (the parent sends one when it stops) kills the process half way. It
 * leaves handlers alone that are not its own.
 */
static struct ltfs_fuse_data *serving;

static void child_stop(int sig)
{
	struct fuse *fuse = serving->fuse;
	(void) sig;

	serving->stop_asked = 1;
	if (fuse)
		fuse_exit(fuse);
}

/* The child: this thread alone, the mounted volume and the open drive */
/*
 * The child serves one volume in one drive. The other drives and the changer belong to
 * the parent: their descriptors go here, without a command to any device, so that the
 * parent is the one process that holds them. The lock was taken before the fork: the
 * list of the drives is whole.
 */
static void child_close_devices(const struct ltfs_fuse_data *vpriv)
{
	struct drive *d;

	for (d = lib.drives; d; d = d->next)
		if (&d->vpriv != vpriv && d->vol && d->vol->device)
			tape_device_close_raw(d->vol->device);
	changer_close_raw(lib.ch);
}

static void child_serve(struct fuse_args *vargs, struct ltfs_fuse_data *vpriv)
{
	struct sigaction sa;
	sigset_t none;
	int ret;

	serving = vpriv;
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = child_stop;
	sigemptyset(&sa.sa_mask);
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGHUP, &sa, NULL);
	/* This thread comes from a worker of FUSE, which blocks these signals: libfuse
	 * wants them in the thread that runs its loop */
	sigemptyset(&none);
	pthread_sigmask(SIG_SETMASK, &none, NULL);

	child_close_fuse();
	child_close_devices(vpriv);
	/* The drive is open in this process too: the mount has nothing to open again */
	vpriv->pid_orig = getpid();
	ret = single_drive_serve(vargs, vpriv);
	fflush(NULL);
	_exit(ret ? 1 : 0);
}

static void job_done(struct drive *d, int ret);

/*
 * One thread per child, until the child ends. A child that ends while no operation is
 * waiting for it (it crashed, or somebody unmounted its file system) is cleaned up after
 * here: the cartridge stays in the drive, and nothing is mounted again on its own.
 */
static void *child_main(void *arg)
{
	struct drive *d = arg;
	char *path = NULL;
	int status = 0, ret;
	bool cleanup;
	pid_t pid;

	pthread_mutex_lock(&lib.lock);
	pid = d->child;
	pthread_mutex_unlock(&lib.lock);

	while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
		;
	/* The last word of the process on the drive */
	drive_record_read(d->serial);

	pthread_mutex_lock(&lib.lock);
	d->child = 0;
	d->child_status = status;
	lib.children--;
	cleanup = d->volume == VOL_MOUNTED && ! d->job && ! lib.stop;
	if (cleanup) {
		d->job = JOB_SERVE;
		strcpy(d->job_tape, d->vol_tape);
		lib.jobs++;
		lib.job_changes++;
		if (asprintf(&path, "%s/%s", lib.mountpoint, d->vol_tape) < 0)
			path = NULL;
	}
	pthread_cond_broadcast(&lib.child_cond);
	pthread_mutex_unlock(&lib.lock);

	if (cleanup) {
		/* An unmount from outside ends the child with 0, after it wrote the index */
		ret = (WIFEXITED(status) && WEXITSTATUS(status) == 0) ? 0 : -LTFS_VOLUME_SERVER_ENDED;
		ltfsmsg(AFS0186W, (int) pid, d->job_tape, d->serial, (unsigned) status);
		/* A child that died leaves its mount behind, with no one to answer */
		if (path && is_mounted(path))
			run_fusermount(path, true);
		free(path);
		pthread_mutex_lock(&lib.lock);
		d->volume = VOL_NONE;
		d->vol_tape[0] = '\0';
		pthread_mutex_unlock(&lib.lock);
		job_done(d, ret);
	}
	return NULL;
}

/* What this process knows of the volume is stale once a child serves it */
/*
 * The file of the condition record of a cartridge: in the state directory of the library,
 * by the barcode the changer reads.
 * @return false when the cartridge has no record
 */
static bool condition_path(const char *barcode, char *path, size_t size)
{
	if (! lib.state_dir || ! barcode[0])
		return false;
	return (size_t) snprintf(path, size, "%s/%s.cond", lib.state_dir, barcode) < size;
}

/*
 * The file of the record of a drive, in the directory of the records of the cartridges; the
 * suffix keeps the two kinds apart.
 */
static bool drive_condition_path(const char *serial, char *path, size_t size)
{
	if (! lib.state_dir || ! serial[0])
		return false;
	return (size_t) snprintf(path, size, "%s/%s.drive", lib.state_dir, serial) < size;
}

/*
 * Take over what the record of a drive says. The process that serves a volume writes it
 * when the drive fails under it; this process reads it where it shows or checks the drive.
 */
static void drive_record_read(const char *serial)
{
	struct ltfs_drive_condition cond;
	char path[PATH_MAX];
	struct drive *d;

	if (! drive_condition_path(serial, path, sizeof(path)) || ltfs_drive_condition_read(path, &cond) < 0)
		return;
	pthread_mutex_lock(&lib.lock);
	d = drive_record(serial, false);
	if (d) {
		d->dev_error = cond.error;
		d->dev_error_time = cond.error_time;
		d->dev_read_errors = cond.read_errors;
		d->dev_last_read_error = cond.last_read_error;
	}
	pthread_mutex_unlock(&lib.lock);
}

/* The same for every drive whose volume another process serves: only there does the
 * record change without this process */
static void drives_records_read(void)
{
	char (*serials)[sizeof(((struct drive *) NULL)->serial)] = NULL;
	size_t n = 0, i;
	struct drive *d;

	if (! lib.state_dir)
		return;
	pthread_mutex_lock(&lib.lock);
	for (d = lib.drives; d; d = d->next)
		if (d->child)
			n++;
	if (n)
		serials = calloc(n, sizeof(*serials));
	for (d = lib.drives, i = 0; serials && d && i < n; d = d->next)
		if (d->child)
			strcpy(serials[i++], d->serial);
	pthread_mutex_unlock(&lib.lock);

	for (i = 0; serials && i < n; i++)
		drive_record_read(serials[i]);
	free(serials);
}

static void parent_forget_volume(struct ltfs_volume *vol)
{
	/* The records are written by the process that serves the volume from here on */
	ltfs_set_condition_file(NULL, vol);
	ltfs_set_drive_condition_file(NULL, vol);
	if (kmi_initialized(vol))
		kmi_destroy(vol);
	if (vol->index)
		ltfs_index_free(&vol->index);
	ltfs_index_alloc(&vol->index, vol);
	/* The index was read by a thread that is about to end: without this its memory
	 * stays with that thread */
	malloc_trim(0);
}

/*
 * Can any drive that this mount uses handle the cartridge? The kind of the cartridge is
 * what a drive said of it, which is in its condition record, and what its barcode tells
 * until a drive has seen it. The tape backend of each drive answers. With no drive in use
 * there is nothing to judge by, and no cartridge is left out. Call with the lock held.
 */
static void tape_judge(struct tape_rec *r)
{
	struct ltfs_condition cond;
	char path[PATH_MAX];
	unsigned drives = 0, able = 0;
	struct drive *d;
	bool known;
	int ret;

	/* What a drive said in an earlier life of the mount is in the record of the cartridge */
	if (! r->cart_type && condition_path(r->barcode, path, sizeof(path)) &&
		ltfs_condition_read(path, &cond) == 0 && cond.media_observed.tv_sec) {
		r->cart_type = (unsigned char) cond.cart_type;
		r->density = (unsigned char) cond.density;
	}
	known = r->cart_type != 0;
	for (d = lib.drives; d; d = d->next) {
		/* An operation that opens or closes the drive holds no device here */
		if (! d->used || ! d->vol || ! d->vol->device)
			continue;
		drives++;
		ret = known
			? tape_is_mountable(d->vol->device, NULL, r->cart_type, r->density)
			: tape_is_mountable(d->vol->device, r->barcode, 0, 0);
		if (ret != MEDIUM_CANNOT_ACCESS)
			able++;
	}
	if (drives && ! able && ! r->unsupported)
		ltfsmsg(AFS0189W, r->barcode, known ? "drive" : "barcode");
	r->unsupported = drives && ! able;
	r->by_drive = known;
}

/* The record of a cartridge, made and judged when it is seen first. Call with the lock held. */
static struct tape_rec *tape_record(const char *barcode)
{
	const unsigned char *c;
	struct tape_rec *r;
	unsigned h = 5381;

	for (c = (const unsigned char *) barcode; *c; c++)
		h = h * 33 + *c;
	h %= TAPE_BUCKETS;
	for (r = lib.tapes[h]; r; r = r->next)
		if (! strcmp(r->barcode, barcode))
			return r;
	if (! barcode[0] || strlen(barcode) >= sizeof(r->barcode))
		return NULL;
	r = calloc(1, sizeof(*r));
	if (! r)
		return NULL;
	strcpy(r->barcode, barcode);
	r->next = lib.tapes[h];
	lib.tapes[h] = r;
	tape_judge(r);
	return r;
}

/* The drives changed: every cartridge is judged again. Call with the lock held. */
static void tape_judge_all(void)
{
	struct tape_rec *r;
	size_t i;

	for (i = 0; i < TAPE_BUCKETS; i++)
		for (r = lib.tapes[i]; r; r = r->next)
			tape_judge(r);
}

/* A drive has the cartridge and says what it is. @return true when no drive can handle it */
static bool tape_judge_again(const char *barcode, struct ltfs_volume *vol)
{
	struct tc_drive_param param;
	struct tape_rec *r;
	bool unsupported;

	memset(&param, 0, sizeof(param));
	if (tape_get_params(vol->device, &param) < 0)
		param.cart_type = 0;
	pthread_mutex_lock(&lib.lock);
	r = tape_record(barcode);
	if (r && param.cart_type) {
		r->cart_type = param.cart_type;
		r->density = param.density;
	}
	if (r)
		tape_judge(r);
	unsupported = r && r->unsupported;
	pthread_mutex_unlock(&lib.lock);
	return unsupported;
}

static bool tape_is_unsupported(const char *barcode, bool *by_drive)
{
	struct tape_rec *r;
	bool unsupported;

	pthread_mutex_lock(&lib.lock);
	r = tape_record(barcode);
	unsupported = r && r->unsupported;
	if (by_drive)
		*by_drive = r && r->by_drive;
	pthread_mutex_unlock(&lib.lock);
	return unsupported;
}

/* What a drive said the cartridge is; false until one did */
static bool tape_kind(const char *barcode, unsigned *cart_type, unsigned *density)
{
	struct tape_rec *r;
	bool known;

	pthread_mutex_lock(&lib.lock);
	r = barcode[0] ? tape_record(barcode) : NULL;
	known = r && r->cart_type;
	if (known) {
		*cart_type = r->cart_type;
		*density = r->density;
	}
	pthread_mutex_unlock(&lib.lock);
	return known;
}

/* Is the cartridge under the operation that runs on the drive? Call with the lock held. */
static bool drive_job_has(const struct drive *d, const char *barcode)
{
	return d->job && barcode[0] && (! strcmp(d->job_tape, barcode) || ! strcmp(d->job_other, barcode));
}

/* Did a request take the cartridge out of use? */
static bool tape_is_out(const char *barcode)
{
	struct tape_out *o;

	pthread_mutex_lock(&lib.lock);
	for (o = lib.tapes_out; o && strcmp(o->barcode, barcode); o = o->next)
		;
	pthread_mutex_unlock(&lib.lock);
	return o != NULL;
}

/* Left out for a reason that is of the barcode, not of the element it is in */
static bool tape_is_left_out(const char *barcode)
{
	return tape_is_unsupported(barcode, NULL) || tape_is_out(barcode);
}

/* Not used by this mount: it is under excluded/tapes, and no operation takes it */
static bool tape_is_excluded(const struct changer_tape *tape)
{
	return ! tape->barcode[0] || tape->base_state == CHANGER_TAPE_CLEANING ||
		tape_is_left_out(tape->barcode);
}

/* Call with the lock held. @return false without memory */
static bool tape_out_add(const char *barcode)
{
	struct tape_out *o;

	for (o = lib.tapes_out; o; o = o->next)
		if (! strcmp(o->barcode, barcode))
			return true;
	if (! barcode[0] || strlen(barcode) >= sizeof(o->barcode) || ! (o = calloc(1, sizeof(*o))))
		return false;
	strcpy(o->barcode, barcode);
	o->next = lib.tapes_out;
	lib.tapes_out = o;
	return true;
}

/*
 * tapes/<BARCODE> to excluded/tapes/: this mount leaves the cartridge alone from now on,
 * in every later life too, and also when the cartridge leaves the library and comes back.
 * A cartridge in a drive, or one that an operation has, goes back to its slot first.
 */
static int tape_exclude(const char *barcode)
{
	struct changer_tape tape;
	struct drive *d;
	int ret;

	ret = changer_find_tape(lib.ch, barcode, &tape);
	if (ret < 0)
		return ret == -LTFS_BARCODE_AMBIGUOUS ? -ENOTUNIQ : -ENOENT;
	if (tape.where == CHANGER_ELEMENT_DATA_TRANSFER)
		return -EBUSY;
	pthread_mutex_lock(&lib.lock);
	ret = lib.stop ? -ESHUTDOWN : 0;
	for (d = lib.drives; d && ret == 0; d = d->next)
		if (drive_job_has(d, barcode))
			ret = -EBUSY;
	if (ret == 0 && ! tape_out_add(barcode))
		ret = -ENOMEM;
	pthread_mutex_unlock(&lib.lock);
	if (ret == 0) {
		ltfsmsg(AFS0194I, barcode, "out of use");
		decisions_save();
	}
	return ret;
}

/*
 * excluded/tapes/<BARCODE> to tapes/: the user takes back the request that left the
 * cartridge out, or says that the barcode is wrong about the kind of the cartridge, which
 * the next load finds out. What a drive said stands.
 */
static int tape_use(const char *barcode)
{
	struct changer_tape tape;
	struct tape_out *o, **link;
	struct tape_rec *r;
	bool taken_back = false;
	int ret = -EPERM;

	/* A cleaning cartridge is no volume, whatever its barcode says of its kind */
	if (changer_find_tape(lib.ch, barcode, &tape) == 0 && tape.base_state == CHANGER_TAPE_CLEANING)
		return -EPERM;
	pthread_mutex_lock(&lib.lock);
	for (link = &lib.tapes_out; (o = *link) != NULL; link = &o->next) {
		if (! strcmp(o->barcode, barcode)) {
			*link = o->next;
			free(o);
			taken_back = true;
			ret = 0;
			break;
		}
	}
	r = tape_record(barcode);
	if (r && r->unsupported && ! r->by_drive) {
		r->unsupported = false;
		ret = 0;
	}
	pthread_mutex_unlock(&lib.lock);
	if (taken_back) {
		ltfsmsg(AFS0194I, barcode, "back in use");
		decisions_save();
	}
	return ret;
}

static void volume_set(struct drive *d, enum volume volume)
{
	pthread_mutex_lock(&lib.lock);
	d->volume = volume;
	if (volume == VOL_NONE)
		d->vol_tape[0] = '\0';
	pthread_mutex_unlock(&lib.lock);
}

/*
 * Mount the volume: move the cartridge into the drive if it is not there, mount in this
 * process, then fork the process that serves the file system on <mountpoint>/<BARCODE>.
 */
static int tape_mount(struct drive *d)
{
	struct fuse_args vargs = FUSE_ARGS_INIT(0, NULL);
	struct changer_drive drive;
	pthread_attr_t attr;
	pthread_t thread;
	char *path = NULL, record[PATH_MAX];
	bool mounted = false, gone = false, read_only;
	unsigned cart_type = 0, density = 0;
	struct ltfs_condition cond;
	int ret, i;
	pid_t pid;

	ret = changer_find_drive(lib.ch, d->serial, &drive);
	if (ret == 0 && ! drive.full) {
		ret = changer_load(lib.ch, d->job_tape, d->serial);
		/* An unformatted or damaged tape still loads; what fails here is the drive */
		if (ret == 0)
			ret = tape_load(d);
	}
	if (ret < 0)
		goto out;

	if (asprintf(&path, "%s/%s", lib.mountpoint, d->job_tape) < 0) {
		path = NULL;
		ret = -LTFS_NO_MEMORY;
		goto out;
	}
	/* libfuse opens the mount point to see that it is empty, and ENXIO is the answer to
	 * everything inside <BARCODE> here: nonempty skips that look */
	ret = copy_args(&lib.vol_args, &vargs);
	if (ret == 0 && (fuse_opt_add_arg(&vargs, path) < 0 || fuse_opt_add_arg(&vargs, "-f") < 0 ||
					 fuse_opt_add_arg(&vargs, "-ononempty") < 0))
		ret = -LTFS_NO_MEMORY;
	if (ret < 0)
		goto out;

	/* The volume gets the options of the command, and the drive that is open already */
	if (! d->vpriv_ready) {
		d->vpriv = *lib.priv;
		d->vpriv.in_library = true;
		d->vpriv.file_table = NULL;
		if (ltfs_mutex_init(&d->vpriv.file_table_lock)) {
			ret = -LTFS_MUTEX_INIT;
			goto out;
		}
		d->vpriv_ready = true;
	}
	d->vpriv.devname = d->serial;
	d->vpriv.data = d->vol;
	d->vpriv.device_opened = true;
	/* A mount that failed leaves the volume without an index structure */
	if (! d->vol->index)
		ltfs_index_alloc(&d->vol->index, d->vol);

	/* The mount adds to what is known about the cartridge, and says how it went */
	read_only = lib.priv->read_only;
	if (condition_path(d->job_tape, record, sizeof(record))) {
		/* A read of this cartridge failed once: its data is copied away, and nothing is
		 * added to it. The record stays until the cartridge leaves the library. */
		if (ltfs_condition_read(record, &cond) == 0 && cond.media_observed.tv_sec && cond.read_errors) {
			if (! read_only)
				ltfsmsg(AFS0188I, d->job_tape, cond.read_errors);
			read_only = true;
		}
		ltfs_set_condition_file(record, d->vol);
		/* What goes wrong in the drive while the volume is served reaches this process
		 * through the record of the drive */
		if (drive_condition_path(d->serial, record, sizeof(record)))
			ltfs_set_drive_condition_file(record, d->vol);
	}
	/* A cartridge of a kind and density that this drive reads and does not write: the
	 * volume would end up read-only in any case, and here the texts say so too */
	if (! read_only && tape_kind(d->job_tape, &cart_type, &density) &&
		tape_is_mountable(d->vol->device, NULL, (unsigned char) cart_type, (unsigned char) density) == MEDIUM_READONLY) {
		ltfsmsg(AFS0198I, d->serial, d->job_tape);
		read_only = true;
	}
	d->vpriv.read_only = read_only;
	/* The volume structure of the drive serves one cartridge after another */
	ltfs_set_readonly_mount(read_only, d->vol);
	pthread_mutex_lock(&lib.lock);
	d->vol_read_only = read_only;
	pthread_mutex_unlock(&lib.lock);

	/* Load, wait until the drive is ready, mount: all that can fail on the tape fails here */
	if (single_drive_setup(&vargs, &d->vpriv) != 0) {
		ret = d->vpriv.setup_error ? d->vpriv.setup_error : -LTFS_MOUNT_ERR;
		parent_forget_volume(d->vol);
		/* The drive has said what the cartridge is. When no drive of this mount can
		 * handle that, the cartridge is not left in one. */
		if (tape_judge_again(d->job_tape, d->vol)) {
			ltfs_release_medium(d->vol);
			i = changer_return(lib.ch, d->serial);
			if (i < 0)
				ltfsmsg(AFS0181W, d->job_tape, d->serial, i);
			else
				ltfsmsg(AFS0180I, d->job_tape, d->serial);
			ret = -LTFS_UNSUPPORTED_MEDIUM;
		}
		goto out;
	}
	tape_judge_again(d->job_tape, d->vol);

	/* The child sees the list of the drives as it is under the lock */
	pthread_mutex_lock(&lib.lock);
	pid = fork();
	if (pid < 0) {
		pthread_mutex_unlock(&lib.lock);
		ret = -LTFS_FORK_ERROR;
		parent_forget_volume(d->vol);
		goto out;
	}
	if (pid == 0) {
		pthread_mutex_unlock(&lib.lock);
		child_serve(&vargs, &d->vpriv);
	}

	d->child = pid;
	lib.children++;
	pthread_attr_init(&attr);
	pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
	ret = pthread_create(&thread, &attr, child_main, d);
	pthread_attr_destroy(&attr);
	if (ret) {
		/* No one would see the child end: stop it now */
		d->child = 0;
		lib.children--;
	}
	pthread_mutex_unlock(&lib.lock);
	parent_forget_volume(d->vol);
	if (ret) {
		kill(pid, SIGKILL);
		waitpid(pid, NULL, 0);
		ret = -LTFS_FORK_ERROR;
		goto out;
	}

	/* The mount, or the end of the child, whichever comes first */
	for (i = 0; i < MOUNT_WAIT * 50 && ! mounted && ! gone; i++) {
		pthread_mutex_lock(&lib.lock);
		gone = d->child == 0;
		pthread_mutex_unlock(&lib.lock);
		mounted = ! gone && is_mounted(path);
		if (! mounted && ! gone)
			usleep(20 * 1000);
	}
	if (! mounted) {
		pthread_mutex_lock(&lib.lock);
		if (d->child)
			kill(d->child, SIGKILL);
		while (d->child)
			pthread_cond_wait(&lib.child_cond, &lib.lock);
		pthread_mutex_unlock(&lib.lock);
		if (is_mounted(path))
			run_fusermount(path, true);
		ret = -LTFS_MOUNT_ERR;
	}

out:
	if (ret < 0) {
		volume_set(d, VOL_NONE);
		ltfsmsg(AFS0183W, d->job_tape, d->serial, ret);
	} else {
		volume_set(d, VOL_MOUNTED);
		ltfsmsg(AFS0182I, d->job_tape, path, d->serial);
	}
	fuse_opt_free_args(&vargs);
	free(path);
	return ret;
}

/*
 * Unmount the volume. A plain unmount, which the kernel refuses while a file is open or a
 * process is inside; when it goes through, the child writes the index and ends. The
 * cartridge stays in the drive.
 */
static int tape_unmount(struct drive *d)
{
	char *path = NULL;
	int ret = 0;

	if (asprintf(&path, "%s/%s", lib.mountpoint, d->job_tape) < 0) {
		path = NULL;
		ret = -LTFS_NO_MEMORY;
	} else if (is_mounted(path) && ! run_fusermount(path, false) && is_mounted(path)) {
		ret = -LTFS_VOLUME_BUSY;
	} else {
		pthread_mutex_lock(&lib.lock);
		while (d->child)
			pthread_cond_wait(&lib.child_cond, &lib.lock);
		pthread_mutex_unlock(&lib.lock);
	}

	if (ret < 0) {
		volume_set(d, VOL_MOUNTED);
		ltfsmsg(AFS0185W, d->job_tape, d->serial, ret);
	} else {
		volume_set(d, VOL_NONE);
		ltfsmsg(AFS0184I, d->job_tape, d->serial);
	}
	free(path);
	return ret;
}

/*
 * The cartridge in the drive goes back to where it came from, and another one takes its
 * place. The new one ends as the old one was: mounted when that was mounted, loaded and
 * no more when that was only in the drive. With a changer that exchanges, the picker
 * makes one trip.
 */
static int tape_exchange(struct drive *d)
{
	char old[CHANGER_VOLTAG_MAX + 1], next[CHANGER_VOLTAG_MAX + 1];
	bool mounted;
	int ret;

	pthread_mutex_lock(&lib.lock);
	mounted = d->volume != VOL_NONE;
	strcpy(old, d->job_tape);
	strcpy(next, d->job_other);
	pthread_mutex_unlock(&lib.lock);

	ret = mounted ? tape_unmount(d) : 0;
	if (ret == 0)
		ret = ltfs_release_medium(d->vol);
	if (ret == 0)
		ret = changer_swap(lib.ch, next, d->serial);
	if (ret < 0) {
		ltfsmsg(AFS0200W, next, old, d->serial, ret);
		return ret;
	}
	ltfsmsg(AFS0199I, next, old, d->serial);

	/* From here the operation is about the cartridge that came */
	pthread_mutex_lock(&lib.lock);
	strcpy(d->job_tape, next);
	strcpy(d->job_other, old);
	pthread_mutex_unlock(&lib.lock);
	ret = tape_load(d);
	if (ret < 0 || ! mounted)
		return ret;

	pthread_mutex_lock(&lib.lock);
	d->volume = VOL_MOUNTING;
	strcpy(d->vol_tape, next);
	pthread_mutex_unlock(&lib.lock);
	return tape_mount(d);
}

/*
 * Read back the volume that a format has just written: mount it in this process, which
 * reads the labels and the index, and unmount it. No file system appears, and the
 * cartridge stays as a format leaves it, in the drive and not mounted. The record of the
 * cartridge gets what a mount finds: the volume, and the capacity that the format gave.
 */
static int volume_read_back(struct drive *d)
{
	struct ltfs_volume *vol = NULL;
	char record[PATH_MAX];
	int ret;

	ret = ltfs_volume_alloc("altfs", &vol);
	if (ret < 0)
		return ret;
	vol->device = d->vol->device;
	vol->kmi_handle = d->vol->kmi_handle;
	if (condition_path(d->job_tape, record, sizeof(record)))
		ltfs_set_condition_file(record, vol);

	ltfs_set_traverse_mode(TRAVERSE_BACKWARD, vol);
	ret = ltfs_mount(false, false, false, false, 0, vol);
	/* Nothing was changed: the unmount writes no index */
	if (ret == 0)
		ret = ltfs_unmount(SYNC_FORMAT, vol);

	ltfs_set_condition_file(NULL, vol);
	vol->device = NULL;
	vol->kmi_handle = NULL;
	ltfs_volume_free(&vol);
	return ret;
}

/* As mkaltfs lays a volume out */
#define FORMAT_INDEX_PART_ID  'a'
#define FORMAT_DATA_PART_ID   'b'
#define FORMAT_INDEX_PART_NUM 0
#define FORMAT_DATA_PART_NUM  1

/*
 * Format the cartridge that is loaded in the drive, as mkaltfs does with its defaults. This
 * process holds the drive: no volume is mounted. The volume of the drive is left as it is
 * for the next mount, and the format works on one of its own with the same device. The
 * label gets the first six characters of the barcode. A cartridge that carries a volume is
 * formatted only when the request says force. The new volume is read back before the
 * operation ends, and the cartridge stays in the drive after it, not mounted.
 */
/*
 * Take the volume off the cartridge in the drive: one partition again, as mkaltfs --wipe
 * leaves it, and with long_wipe a long erase of the whole tape after that, which takes
 * hours. The cartridge stays in the drive.
 */
static int volume_unformat(struct drive *d)
{
	const struct format_opts *o = &d->format;
	struct ltfs_volume *vol = NULL;
	char record[PATH_MAX];
	int ret;

	ltfsmsg(AFS0214I, d->job_tape, d->serial, o->long_wipe ? ", with a long erase" : "");
	ret = ltfs_volume_alloc("altfs", &vol);
	if (ret < 0)
		goto out;
	vol->device = d->vol->device;
	vol->kmi_handle = d->vol->kmi_handle;
	if (condition_path(d->job_tape, record, sizeof(record)))
		ltfs_set_condition_file(record, vol);
	vol->append_only_mode = false;
	vol->set_pew = false;
	ret = ltfs_setup_device(vol);
	if (ret == 0)
		ret = ltfs_unformat_tape(vol, o->long_wipe, o->destructive);
	if (ret < 0)
		goto out;

	ltfsmsg(AFS0215I, d->job_tape, d->serial);
	/* No volume is there any more, and the record says so without a mount that finds out */
	condition_formatted(vol);
	condition_mounted(-LTFS_NOT_PARTITIONED, vol);
	tape_judge_again(d->job_tape, d->vol);

out:
	if (ret < 0)
		ltfsmsg(AFS0216E, d->job_tape, d->serial, ret);
	if (vol) {
		ltfs_set_condition_file(NULL, vol);
		vol->device = NULL;
		vol->kmi_handle = NULL;
		ltfs_volume_free(&vol);
	}
	return ret;
}

static int volume_format(struct drive *d)
{
	struct ltfs_volume *vol = NULL, *probe = NULL;
	const struct format_opts *o = &d->format;
	unsigned long blocksize = LTFS_DEFAULT_BLOCKSIZE, fit;
	unsigned int max_blksize = 0;
	char record[PATH_MAX], volser[7];
	bool is_worm = false, formatted = false;
	int ret;

	ltfsmsg(AFS0195I, d->job_tape, d->serial);
	ret = ltfs_volume_alloc("altfs", &vol);
	if (ret < 0)
		goto out;
	vol->device = d->vol->device;
	vol->kmi_handle = d->vol->kmi_handle;
	if (condition_path(d->job_tape, record, sizeof(record)))
		ltfs_set_condition_file(record, vol);

	snprintf(volser, sizeof(volser), "%.6s", d->job_tape);
	ret = ltfs_set_volume_name(o->volume_name[0] ? o->volume_name : NULL, vol);
	if (ret == 0)
		ret = ltfs_reset_capacity(! o->keep_capacity, vol);
	if (ret == 0)
		ret = ltfs_set_barcode(strlen(volser) == 6 ? volser : NULL, vol);
	if (ret < 0)
		goto out;
	ltfs_set_compression(! o->no_compression, vol);

	vol->append_only_mode = false;
	vol->set_pew = false;
	ret = ltfs_setup_device(vol);
	if (ret < 0)
		goto out;
	/* Without a size in the request, no block that the drive or the path to it cannot take
	 * in one command. A size in the request that is too large is refused by the format. */
	if (o->blocksize) {
		blocksize = o->blocksize;
	} else if (tape_get_max_blocksize(vol->device, &max_blksize) == 0 && max_blksize < blocksize) {
		for (fit = LTFS_MIN_BLOCKSIZE; fit * 2 <= max_blksize; fit *= 2)
			;
		blocksize = fit;
	}
	ret = ltfs_set_blocksize(blocksize, vol);
	if (ret < 0)
		goto out;
	ltfs_set_partition_map(FORMAT_DATA_PART_ID, FORMAT_INDEX_PART_ID,
						   FORMAT_DATA_PART_NUM, FORMAT_INDEX_PART_NUM, vol);

	if (! o->force) {
		ret = ltfs_volume_alloc("altfs", &probe);
		if (ret < 0)
			goto out;
		probe->device = vol->device;
		probe->kmi_handle = vol->kmi_handle;
		ret = ltfs_start_mount(true, probe);
		probe->device = NULL;
		probe->kmi_handle = NULL;
		ltfs_volume_free(&probe);
		/* Anything but "no volume here" keeps the cartridge as it is */
		if (ret != -LTFS_NOT_PARTITIONED && ret != -LTFS_LABEL_INVALID && ret != -LTFS_LABEL_MISMATCH) {
			if (ret == 0)
				ret = -LTFS_FORMATTED;
			goto out;
		}
	} else {
		ret = tape_load_tape(vol->device, vol->kmi_handle, false);
		if (ret < 0)
			goto out;
	}

	ret = tape_get_worm_status(vol->device, &is_worm);
	if (ret == 0)
		ret = index_criteria_set_allow_update(! is_worm, vol);
	/* A WORM cartridge takes no rules, as with mkaltfs */
	if (ret == 0 && o->rules[0])
		ret = is_worm ? -LTFS_POLICY_IMMUTABLE : ltfs_override_policy(o->rules, true, vol);
	/* The density is for the cartridges that take more than one; the drive is asked
	 * whether it writes this one on this cartridge */
	if (ret == 0)
		ret = ltfs_format_tape(vol, o->density, o->destructive);
	if (ret < 0)
		goto out;

	vol->t_attr = calloc(1, sizeof(struct tape_attr));
	if (vol->t_attr) {
		set_tape_attribute(vol, vol->t_attr);
		tape_format_attribute_to_cm(vol->device, vol->t_attr);
	}
	ltfsmsg(AFS0196I, d->job_tape, d->serial, ltfs_get_volume_uuid(vol));
	/* What was known of the volume before is void */
	condition_formatted(vol);
	/* The format can change the density, and with it the drives that handle the cartridge */
	tape_judge_again(d->job_tape, d->vol);
	formatted = true;

out:
	if (ret < 0)
		ltfsmsg(AFS0197E, d->job_tape, d->serial, ret);
	if (vol) {
		ltfs_set_condition_file(NULL, vol);
		vol->device = NULL;
		vol->kmi_handle = NULL;
		ltfs_volume_free(&vol);
	}
	if (formatted) {
		ret = volume_read_back(d);
		if (ret < 0)
			ltfsmsg(AFS0202E, d->job_tape, d->serial, ret);
	}
	return ret;
}

/*
 * Check the volume of the cartridge that is loaded in the drive, or take it back to an
 * earlier index, as altfsck does. This process holds the drive: no volume is mounted, and
 * the cartridge stays in the drive after the operation, not mounted. The check repairs
 * what a mount with recovery repairs, and with its options a missing EOD too. How it
 * ended is kept for the texts of the drive and of the cartridge.
 */
static int volume_check(struct drive *d)
{
	bool rollback = d->job == JOB_ROLLBACK, list = d->job == JOB_LIST;
	struct text points;
	struct ltfs_index_info *point;
	unsigned int n_points = 0;
	struct ltfs_check_opts opts;
	struct ltfs_check_result result;
	struct ltfs_volume *vol = NULL;
	char record[PATH_MAX];
	int ret;

	memset(&opts, 0, sizeof(opts));
	memset(&result, 0, sizeof(result));
	result.verdict = LTFS_CHECK_FAILED;
	result.eod_ip = result.eod_dp = EOD_UNKNOWN;
	result.readonly_ip = result.readonly_dp = 1;
	opts.deep_recovery = d->check.deep_recovery;
	opts.recover_blocks = d->check.full_recovery;
	opts.generation = d->check.generation;
	opts.erase_history = d->check.erase_history;
	opts.dry_run = d->check.dry_run;
	opts.traverse_mode = TRAVERSE_BACKWARD;
	memset(&points, 0, sizeof(points));

	if (list)
		ltfsmsg(AFS0209I, d->job_tape, d->serial);
	else if (rollback)
		ltfsmsg(AFS0206I, d->job_tape, d->serial, opts.generation);
	else
		ltfsmsg(AFS0203I, d->job_tape, d->serial);

	ret = ltfs_volume_alloc("altfs", &vol);
	if (ret < 0)
		goto out;
	vol->device = d->vol->device;
	vol->kmi_handle = d->vol->kmi_handle;
	if (condition_path(d->job_tape, record, sizeof(record)))
		ltfs_set_condition_file(record, vol);
	vol->append_only_mode = false;
	vol->set_pew = false;
	ret = ltfs_setup_device(vol);
	if (ret < 0)
		goto out;

	if (list) {
		/* The volume is mounted in memory to walk its indexes and is given up as it is */
		ret = ltfs_list_rollback_points(&opts, &result, vol);
	} else if (rollback) {
		ret = ltfs_rollback(&opts, &result, vol);
		/* The rollback leaves the volume mounted when it went anywhere: nothing is
		 * changed since, and the unmount writes no index */
		if (ret == 0 && ! result.current)
			ret = ltfs_unmount(SYNC_ROLLBACK, vol);
	} else {
		ret = ltfs_check_volume(&opts, &result, vol);
	}

out:
	for (point = result.points; point; point = point->next)
		n_points++;
	if (list) {
		/* The text of rollback-points: what was asked and how it ended, then an index a line */
		json_open(&points, NULL);
		json_int(&points, "schema", TEXT_SCHEMA);
		json_str(&points, "tape", d->job_tape);
		json_str(&points, "drive", d->serial);
		json_int(&points, "result", ret < 0 ? -ret : 0);
		json_int(&points, "points", n_points);
		json_close(&points);
		text_add(&points, "\n");
		for (point = result.points; point; point = point->next) {
			char partition[2] = { point->selfptr.partition, '\0' };

			json_open(&points, NULL);
			if (point->generation == (unsigned int) -1)
				json_null(&points, "generation");
			else
				json_int(&points, "generation", point->generation);
			json_time(&points, "time", &point->mod_time);
			json_str(&points, "partition", partition);
			json_int(&points, "block", point->selfptr.block);
			json_str(&points, "commit_message", point->commit_message);
			json_close(&points);
			text_add(&points, "\n");
		}
		if (points.failed) {
			free(points.buf);
			points.buf = NULL;
			if (ret == 0)
				ret = -LTFS_NO_MEMORY;
		}
	}

	if (ret < 0)
		ltfsmsg(list ? AFS0211E : rollback ? AFS0208E : AFS0205E, d->job_tape, d->serial, ret);
	else if (list)
		ltfsmsg(AFS0210I, d->job_tape, d->serial, n_points);
	else if (rollback)
		ltfsmsg(AFS0207I, d->job_tape, d->serial, result.generation_after);
	else
		ltfsmsg(AFS0204I, d->job_tape, d->serial,
				result.verdict == LTFS_CHECK_CORRECTED ? "corrected" : "consistent", result.generation_after);

	pthread_mutex_lock(&lib.lock);
	d->checked.job = d->job;
	strcpy(d->checked.tape, d->job_tape);
	d->checked.code = ret < 0 ? -ret : 0;
	d->checked.opts = opts;
	d->checked.has_point = result.point != NULL;
	d->checked.point_generation = result.point ? result.point->generation : 0;
	d->checked.result = result;
	d->checked.result.point = NULL;
	d->checked.result.points = NULL;
	d->checked.n_points = n_points;
	if (list) {
		free(d->points);
		d->points = points.buf;
	}
	get_current_timespec(&d->checked.finished);
	pthread_mutex_unlock(&lib.lock);

	ltfs_check_result_free(&result);
	if (vol) {
		ltfs_set_condition_file(NULL, vol);
		vol->device = NULL;
		vol->kmi_handle = NULL;
		ltfs_volume_free(&vol);
	}
	return ret;
}

static void job_done(struct drive *d, int ret)
{
	pthread_mutex_lock(&lib.lock);
	if (ret == 0 && (d->job == JOB_USE || d->job == JOB_EXCLUDE)) {
		d->used = d->job == JOB_USE;
		tape_judge_all();
	}

	strcpy(d->last_tape, d->job_tape);
	strcpy(d->last_other, d->job_other);
	d->job_tape[0] = '\0';
	d->job_other[0] = '\0';
	d->last_job = d->job;
	d->last_result = ret < 0 ? -ret : ret;
	get_current_timespec(&d->last_finished);
	d->job = JOB_NONE;
	lib.jobs--;
	lib.job_changes++;
	pthread_cond_broadcast(&lib.job_cond);
	pthread_mutex_unlock(&lib.lock);
}

/*
 * Ask the drive about itself after an operation, while this process is the one that
 * talks to it: not while a child serves its volume. Nothing asks it between operations.
 */
static void drive_observe(struct drive *d, int result)
{
	struct ltfs_drive_condition cond;
	struct ltfs_volume *vol;
	char path[PATH_MAX];
	uint64_t alert = 0;
	enum job job;
	bool ask, known, recorded, changed = false;

	/* What the operation, or the volume that it ended, left in the record of the drive */
	recorded = drive_condition_path(d->serial, path, sizeof(path));
	drive_record_read(d->serial);

	pthread_mutex_lock(&lib.lock);
	job = d->job;
	vol = d->vol;
	ask = vol && job != JOB_EXCLUDE && d->volume == VOL_NONE && ! d->child;
	pthread_mutex_unlock(&lib.lock);

	known = ask && tape_get_tape_alert(vol->device, &alert) == 0;

	pthread_mutex_lock(&lib.lock);
	if (known) {
		d->dev_alert = alert;
		get_current_timespec(&d->dev_observed);
	}
	if (job == JOB_USE || job == JOB_EXCLUDE) {
		/* Opened again, or given up: the place where somebody decides that it is well */
		d->dev_error = 0;
		memset(&d->dev_error_time, 0, sizeof(d->dev_error_time));
		d->dev_read_errors = 0;
		memset(&d->dev_last_read_error, 0, sizeof(d->dev_last_read_error));
		if (job == JOB_EXCLUDE || result < 0) {
			d->dev_alert = 0;
			memset(&d->dev_observed, 0, sizeof(d->dev_observed));
		}
		if (recorded)
			unlink(path);
	} else if (result < 0 && ltfs_condition_is_device_error(-result)) {
		d->dev_error = -result;
		get_current_timespec(&d->dev_error_time);
		changed = true;
	}
	cond.error = d->dev_error;
	cond.error_time = d->dev_error_time;
	cond.read_errors = d->dev_read_errors;
	cond.last_read_error = d->dev_last_read_error;
	pthread_mutex_unlock(&lib.lock);

	/* Kept for the next life of the mount: the error stays until the drive is opened
	 * again by a request, not by a restart */
	if (changed && recorded)
		ltfs_drive_condition_write(path, &cond);
}

static void *job_main(void *arg)
{
	struct drive *d = arg;
	enum job job = d->job;
	int ret;

	switch (d->job) {
		case JOB_USE:     ret = drive_open(d); break;
		case JOB_EXCLUDE: ret = drive_close(d); break;
		case JOB_MOVE:    ret = tape_move(d); break;
		case JOB_RETURN:  ret = tape_return(d); break;
		case JOB_MOUNT:   ret = tape_mount(d); break;
		case JOB_UNMOUNT: ret = tape_unmount(d); break;
		case JOB_FORMAT:  ret = volume_format(d); break;
		case JOB_UNFORMAT: ret = volume_unformat(d); break;
		case JOB_CHECK:
		case JOB_ROLLBACK:
		case JOB_LIST:     ret = volume_check(d); break;
		case JOB_EXCHANGE: ret = tape_exchange(d); break;
		default:          ret = -LTFS_UNSUPPORTED; break;
	}
	drive_observe(d, ret);
	/* What was asked for is kept, before the operation shows as ended: a drive that could
	 * not be opened is tried again by the next life of the mount. A drive that could not
	 * be closed is still in use. */
	if (job == JOB_USE || (job == JOB_EXCLUDE && ret == 0)) {
		pthread_mutex_lock(&lib.lock);
		d->decided = true;
		d->wanted = job == JOB_USE;
		pthread_mutex_unlock(&lib.lock);
		decisions_save();
	}
	job_done(d, ret);
	/* The operation may have read the whole library again */
	records_sweep();
	return NULL;
}

/*
 * Can the operation start on the drive now? The same answer for the rename that asks for
 * it and for "actions" of the texts. Call with the lock held.
 * @param d  the record of the drive, NULL for a drive that was never touched
 * @return 0 or a negative errno
 */
static int job_check(const struct drive *d, enum job job, const char *tape)
{
	const struct drive *other;

	if (lib.stop)
		return -ESHUTDOWN;
	if (d && d->job)
		return -EBUSY;
	if ((d && d->used) == (job == JOB_USE))
		return -ENOENT;
	/* A drive with a volume is not given up, and a volume is mounted once */
	if (job == JOB_EXCLUDE && d->volume != VOL_NONE)
		return -EBUSY;
	if (job == JOB_MOUNT && d->volume != VOL_NONE)
		return -EEXIST;
	/* A drive with an error of its own takes no cartridge and mounts none: what is in it
	 * can go back */
	if ((job == JOB_MOUNT || job == JOB_MOVE) && d->dev_error)
		return -EIO;
	if (job == JOB_UNMOUNT && (d->volume != VOL_MOUNTED || ! tape || strcmp(d->vol_tape, tape)))
		return -EINVAL;
	if (job == JOB_MOVE && d->volume != VOL_NONE)
		return -EBUSY;
	/* A cartridge comes into the drive, as with a move; the one in it may be mounted */
	if (job == JOB_EXCHANGE && d->dev_error)
		return -EIO;
	if (job == JOB_EXCHANGE && d->volume != VOL_NONE && d->volume != VOL_MOUNTED)
		return -EBUSY;
	/* The cartridge is in the drive and not mounted, and the drive is sound */
	if ((job == JOB_FORMAT || job == JOB_UNFORMAT || job == JOB_CHECK || job == JOB_ROLLBACK || job == JOB_LIST) && d->volume != VOL_NONE)
		return -EBUSY;
	if ((job == JOB_FORMAT || job == JOB_UNFORMAT || job == JOB_CHECK || job == JOB_ROLLBACK || job == JOB_LIST) && d->dev_error)
		return -EIO;
	/* A cartridge that this drive reads and does not write takes none of what writes. The
	 * backend answers from its table of drives and cartridges: no command is sent. */
	if (job == JOB_FORMAT || job == JOB_UNFORMAT || job == JOB_CHECK || job == JOB_ROLLBACK) {
		struct tape_rec *r = tape && tape[0] ? tape_record(tape) : NULL;

		if (r && r->cart_type && d->vol && d->vol->device &&
			tape_is_mountable(d->vol->device, NULL, (unsigned char) r->cart_type,
							  (unsigned char) r->density) == MEDIUM_READONLY)
			return -EROFS;
	}
	/* One operation at a time on a cartridge, too */
	for (other = lib.drives; tape && other; other = other->next)
		if (drive_job_has(other, tape))
			return -EBUSY;
	return 0;
}

static bool job_possible(const char *serial, enum job job, const char *tape)
{
	bool possible;

	pthread_mutex_lock(&lib.lock);
	possible = job_check(drive_record(serial, false), job, tape) == 0;
	pthread_mutex_unlock(&lib.lock);
	return possible;
}

/*
 * Start an operation on a drive. The checks are made here, and the caller gets their
 * result; how the operation itself ends is in the text of the drive.
 * @return 0 or a negative errno
 */
static int job_start(const char *serial, enum job job, const char *tape)
{
	pthread_attr_t attr;
	pthread_t thread;
	struct drive *d;
	int ret;

	pthread_mutex_lock(&lib.lock);
	d = drive_record(serial, true);
	ret = d ? job_check(d, job, tape) : -ENOMEM;
	if (ret == 0) {
		snprintf(d->job_tape, sizeof(d->job_tape), "%s", tape ? tape : "");
		pthread_attr_init(&attr);
		pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
		d->job = job;
		lib.jobs++;
		lib.job_changes++;
		/* <BARCODE> is in the root from now on: the mount needs the directory */
		if (job == JOB_MOUNT) {
			d->volume = VOL_MOUNTING;
			strcpy(d->vol_tape, d->job_tape);
		} else if (d->volume == VOL_MOUNTED && (job == JOB_UNMOUNT || job == JOB_RETURN || job == JOB_EXCHANGE)) {
			d->volume = VOL_UNMOUNTING;
		}
		ret = pthread_create(&thread, &attr, job_main, d);
		pthread_attr_destroy(&attr);
		if (ret) {
			ltfsmsg(AFS0177E, job_name(job), serial, ret);
			if (job == JOB_MOUNT) {
				d->volume = VOL_NONE;
				d->vol_tape[0] = '\0';
			} else if (d->volume == VOL_UNMOUNTING) {
				d->volume = VOL_MOUNTED;
			}
			d->job = JOB_NONE;
			d->job_tape[0] = '\0';
			lib.jobs--;
			ret = -EAGAIN;
		}
	}
	pthread_mutex_unlock(&lib.lock);
	return ret;
}

/* The number of unlabeled<n>, or -1 when the name is not of that form */
static long unlabeled_number(const char *name)
{
	char *end;
	long n;

	if (strncmp(name, UNLABELED, strlen(UNLABELED)))
		return -1;
	name += strlen(UNLABELED);
	if (*name < '0' || *name > '9' || (*name == '0' && name[1]))
		return -1;
	n = strtol(name, &end, 10);
	return *end ? -1 : n;
}

/* Take a path apart. Whether the names in it exist is for node_exists(). */
static void resolve(const char *path, struct where *w)
{
	char buf[256], *c[4] = { NULL, NULL, NULL, NULL }, *save = NULL, *tok;
	bool deep = false;
	int n = 0;

	memset(w, 0, sizeof(*w));
	w->node = NODE_NONE;
	/* Only a path inside a volume can be longer, and its first name is all that counts */
	snprintf(buf, sizeof(buf), "%s", path);
	for (tok = strtok_r(buf, "/", &save); tok; tok = strtok_r(NULL, "/", &save)) {
		if (n == 4) {
			deep = true;
			break;
		}
		c[n++] = tok;
	}

	if (n == 0) {
		w->node = NODE_ROOT;
	} else if (strcmp(c[0], "tapes") && strcmp(c[0], "drives") && strcmp(c[0], "ie-slot") &&
			   strcmp(c[0], "excluded") && strcmp(c[0], LIBRARY)) {
		/* Any other name in the root can only be a volume */
		if (strlen(c[0]) <= CHANGER_VOLTAG_MAX) {
			w->node = n == 1 ? NODE_VOLUME : NODE_VOLUME_INSIDE;
			strcpy(w->tape, c[0]);
		}
	} else if (deep) {
		return;
	} else if (! strcmp(c[0], LIBRARY)) {
		if (n == 1)
			w->node = NODE_LIBRARY;
		else if (n == 2 && ! strcmp(c[1], STATUS))
			w->node = NODE_LIBRARY_STATUS;
		else if (n == 2 && ! strcmp(c[1], REFRESH))
			w->node = NODE_LIBRARY_REFRESH;
	} else if (! strcmp(c[0], "tapes")) {
		if (n == 1)
			w->node = NODE_TAPES;
		else if (n == 2 && ! strcmp(c[1], LIST))
			w->node = NODE_TAPES_LIST;
		else if (n == 2 && strlen(c[1]) < sizeof(w->tape)) {
			w->node = NODE_TAPE;
			strcpy(w->tape, c[1]);
		}
	} else if (! strcmp(c[0], "drives")) {
		if (n == 1)
			w->node = NODE_DRIVES;
		else if (n == 2 && ! strcmp(c[1], LIST))
			w->node = NODE_DRIVES_LIST;
		else if (n <= 3 && strlen(c[1]) < sizeof(w->drive)) {
			strcpy(w->drive, c[1]);
			if (n == 2)
				w->node = NODE_DRIVE_DIR;
			else if (! strcmp(c[2], STATUS))
				w->node = NODE_DRIVE_STATUS;
			else if (! strcmp(c[2], FORMAT))
				w->node = NODE_DRIVE_FORMAT;
			else if (! strcmp(c[2], UNFORMAT))
				w->node = NODE_DRIVE_UNFORMAT;
			else if (! strcmp(c[2], CHECK))
				w->node = NODE_DRIVE_CHECK;
			else if (! strcmp(c[2], ROLLBACK))
				w->node = NODE_DRIVE_ROLLBACK;
			else if (! strcmp(c[2], POINTS))
				w->node = NODE_DRIVE_POINTS;
			else if (strlen(c[2]) < sizeof(w->tape)) {
				w->node = NODE_DRIVE_TAPE;
				strcpy(w->tape, c[2]);
			}
		}
	} else if (! strcmp(c[0], "ie-slot")) {
		if (n == 1)
			w->node = NODE_IE;
		else if (n == 2 && strlen(c[1]) < sizeof(w->tape)) {
			w->node = NODE_IE_TAPE;
			strcpy(w->tape, c[1]);
		}
	} else if (! strcmp(c[0], "excluded")) {
		if (n == 1)
			w->node = NODE_EXCLUDED;
		else if (! strcmp(c[1], "tapes")) {
			if (n == 2)
				w->node = NODE_EXCLUDED_TAPES;
			else if (n == 3 && ! strcmp(c[2], LIST))
				w->node = NODE_EXCLUDED_TAPES_LIST;
			else if (n == 3 && strlen(c[2]) < sizeof(w->tape)) {
				w->node = NODE_EXCLUDED_TAPE;
				strcpy(w->tape, c[2]);
			}
		} else if (! strcmp(c[1], "drives")) {
			if (n == 2)
				w->node = NODE_EXCLUDED_DRIVES;
			else if (n == 3 && ! strcmp(c[2], LIST))
				w->node = NODE_EXCLUDED_DRIVES_LIST;
			else if (n == 3 && strlen(c[2]) < sizeof(w->drive)) {
				w->node = NODE_EXCLUDED_DRIVE;
				strcpy(w->drive, c[2]);
			}
		}
	}
}

/* Is the cartridge with this barcode in the element the caller means? */
static bool tape_is_at(const char *barcode, enum changer_element_type type, uint16_t address)
{
	struct changer_inventory inv;
	struct changer_tape tape;
	bool found = false;
	size_t i;
	int ret;

	ret = changer_find_tape(lib.ch, barcode, &tape);
	if (ret == 0)
		return tape.where == type && (! address || tape.address == address);
	if (ret != -LTFS_BARCODE_AMBIGUOUS || changer_inventory(lib.ch, &inv) < 0)
		return false;
	/* Two cartridges carry the barcode: one of them may be there */
	for (i = 0; i < inv.n_tapes - inv.n_unlabeled && ! found; i++)
		found = ! strcmp(inv.tapes[i].barcode, barcode) && inv.tapes[i].where == type &&
			(! address || inv.tapes[i].address == address);
	changer_inventory_free(&inv);
	return found;
}

/* The volume of a cartridge, VOL_NONE when it has none. serial and read_only may be NULL. */
static enum volume volume_mode_of(const char *barcode, char *serial, size_t size, bool *read_only)
{
	enum volume volume = VOL_NONE;
	struct drive *d;

	if (serial)
		serial[0] = '\0';
	pthread_mutex_lock(&lib.lock);
	for (d = lib.drives; d && barcode[0]; d = d->next) {
		if (d->volume != VOL_NONE && ! strcmp(d->vol_tape, barcode)) {
			volume = d->volume;
			if (read_only)
				*read_only = d->vol_read_only;
			if (serial)
				snprintf(serial, size, "%s", d->serial);
			break;
		}
	}
	pthread_mutex_unlock(&lib.lock);
	return volume;
}

static enum volume volume_of(const char *barcode, char *serial, size_t size)
{
	return volume_mode_of(barcode, serial, size, NULL);
}

/* Is there such an object now? */
static bool node_exists(const struct where *w)
{
	struct changer_inventory inv;
	struct changer_drive drive;
	struct changer_tape tape;
	bool found;
	long n;
	int ret;

	switch (w->node) {
		case NODE_NONE:
		case NODE_LIBRARY_REFRESH:
			return false;
		case NODE_VOLUME:
		case NODE_VOLUME_INSIDE:
			return volume_of(w->tape, NULL, 0) != VOL_NONE;
		case NODE_TAPE:
			if (unlabeled_number(w->tape) >= 0)
				return false;
			/* A barcode that two cartridges carry is still one name here */
			ret = changer_find_tape(lib.ch, w->tape, &tape);
			return ret == -LTFS_BARCODE_AMBIGUOUS ? ! tape_is_left_out(w->tape)
				: ret == 0 && ! tape_is_excluded(&tape);
		case NODE_DRIVE_DIR:
		case NODE_DRIVE_STATUS:
		case NODE_DRIVE_FORMAT:
		case NODE_DRIVE_UNFORMAT:
		case NODE_DRIVE_CHECK:
		case NODE_DRIVE_ROLLBACK:
		case NODE_DRIVE_POINTS:
			return drive_is_used(w->drive) && changer_find_drive(lib.ch, w->drive, &drive) == 0;
		case NODE_DRIVE_TAPE:
			return drive_is_used(w->drive) && changer_find_drive(lib.ch, w->drive, &drive) == 0 &&
				drive.full && drive.barcode[0] && ! strcmp(drive.barcode, w->tape);
		case NODE_IE_TAPE:
			return tape_is_at(w->tape, CHANGER_ELEMENT_IMPORT_EXPORT, 0);
		case NODE_EXCLUDED_TAPE:
			n = unlabeled_number(w->tape);
			if (n < 0) {
				ret = changer_find_tape(lib.ch, w->tape, &tape);
				return ret == -LTFS_BARCODE_AMBIGUOUS ? tape_is_left_out(w->tape)
					: ret == 0 && tape_is_excluded(&tape);
			}
			if (changer_inventory(lib.ch, &inv) < 0)
				return false;
			found = (size_t) n < inv.n_unlabeled;
			changer_inventory_free(&inv);
			return found;
		case NODE_EXCLUDED_DRIVE:
			return ! drive_is_used(w->drive) && changer_find_drive(lib.ch, w->drive, &drive) == 0;
		default:
			return true;
	}
}

static const char *drive_of(const struct changer_tape *tape, const struct changer_inventory *inv)
{
	size_t i;

	if (tape->where == CHANGER_ELEMENT_DATA_TRANSFER)
		for (i = 0; i < inv->n_drives; i++)
			if (inv->drives[i].address == tape->address)
				return inv->drives[i].serial;
	return "";
}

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

static void json_overall(struct text *t, struct overall o)
{
	json_str(t, "status", o.status);
	json_str(t, "severity", o.severity);
}

/* The changer moves no cartridge while it does not answer or its tables are in doubt */
static int library_can_move(const struct changer_inventory *inv)
{
	return inv->ready && ! inv->stale ? 0 : -EAGAIN;
}

static int library_can_move_now(void)
{
	struct changer_inventory inv;
	int ret;

	if (changer_inventory(lib.ch, &inv) < 0)
		return -EIO;
	ret = library_can_move(&inv);
	changer_inventory_free(&inv);
	return ret;
}

static struct overall library_overall(const struct changer_inventory *inv)
{
	bool stop;

	pthread_mutex_lock(&lib.lock);
	stop = lib.stop;
	pthread_mutex_unlock(&lib.lock);
	if (stop)
		return (struct overall) { "STOPPING", SEV_INFO };
	if (! inv->ready)
		return (struct overall) { "NOT_READY", SEV_ERROR };
	if (inv->stale)
		return (struct overall) { "STALE", SEV_WARNING };
	return (struct overall) { "AVAILABLE", SEV_OK };
}

/*
 * A drive that was asked for and could not be opened is not EXCLUDED, which is a decision.
 */
static bool is_cleaning(const struct changer_tape *tape);

static struct overall drive_overall(const struct changer_drive *d, const struct drive *rec,
									const struct changer_inventory *inv)
{
	size_t i, cleaners = 0;

	bool open_failed = ! rec->used && rec->last_job == JOB_USE && rec->last_result;

	if (! rec->used && ! open_failed)
		return (struct overall) { "EXCLUDED", SEV_INFO };
	if (! d->accessible || d->exception)
		return (struct overall) { "INACCESSIBLE", SEV_WARNING };
	if (open_failed)
		return (struct overall) { "OPEN_FAILED", SEV_ERROR };
	if (rec->dev_error)
		return (struct overall) { "DEVICE_ERROR", SEV_ERROR };
	/* The cartridge is still there after a return that failed */
	if (d->full && rec->last_job == JOB_RETURN && rec->last_result)
		return (struct overall) { "STUCK", SEV_ERROR };
	/*
	 * Cleaning is left to the library, which does it when the drive is empty. The drive
	 * stays in need of it only when the library has no cleaning cartridge.
	 */
	for (i = 0; i < inv->n_tapes; i++)
		if (is_cleaning(&inv->tapes[i]))
			cleaners++;
	if (! d->full && (rec->dev_alert & ALERT_CLEAN) && ! cleaners)
		return (struct overall) { "NEED_CLEANING", SEV_WARNING };
	return (struct overall) { "AVAILABLE", SEV_OK };
}

static bool is_cleaning(const struct changer_tape *tape)
{
	return tape->base_state == CHANGER_TAPE_CLEANING;
}

static struct overall tape_overall(const struct changer_tape *tape, const struct ltfs_condition *c,
								   bool unsupported)
{
	bool format = c->format_observed.tv_sec != 0;
	int mount = c->mount_result < 0 ? -c->mount_result : c->mount_result;

	/* Not used at all, not reachable, not told apart */
	if (! tape->barcode[0] || is_cleaning(tape) || unsupported)
		return (struct overall) { "EXCLUDED", SEV_INFO };
	if (tape->base_state == CHANGER_TAPE_NOT_ACCESSIBLE)
		return (struct overall) { "INACCESSIBLE", SEV_WARNING };
	if (tape->state == CHANGER_TAPE_DUPLICATE)
		return (struct overall) { "DUPLICATED", SEV_WARNING };

	/* What was written cannot be read: worse than a tape that cannot be written */
	if (c->media_observed.tv_sec && c->read_errors)
		return (struct overall) { "READ_ERROR", SEV_DEGRADED };
	if (format && ! mount && IS_DOUBLE_WRITE_PERM(c->lock))
		return (struct overall) { "WRITE_ERROR", SEV_DEGRADED };
	if (format && ! mount && IS_SINGLE_WRITE_PERM(c->lock))
		return (struct overall) { "WRITE_FENCED", SEV_DEGRADED };

	if (format && mount) {
		switch (mount) {
			/* Without its key a tape does not even show its label: before NEED_FORMAT */
			case EDEV_CRYPTO_ERROR:
			case EDEV_KEY_SERVICE_ERROR:
			case EDEV_KEY_CHANGE_DETECTED:
			case EDEV_KEY_REQUIRED:
				return (struct overall) { "UNDECRYPTABLE", SEV_ERROR };
			case LTFS_LABEL_POSSIBLE_VALID:
				return (struct overall) { "NEED_HBA_CHECK", SEV_ERROR };
			case LTFS_NOT_PARTITIONED:
			case LTFS_LABEL_INVALID:
				return (struct overall) { "NEED_FORMAT", SEV_INFO };
			case LTFS_INDEX_INVALID:
			case LTFS_INCONSISTENT:
			case LTFS_BOTH_EOD_MISSING:
			case LTFS_NO_INDEX:
				return (struct overall) { "NEED_RECOVERY", SEV_ERROR };
			default:
				return (struct overall) { "MOUNT_FAILED", SEV_ERROR };
		}
	}
	if (! format)
		return (struct overall) { "NOT_MOUNTED_YET", SEV_OK };
	/* The index in memory did not reach the tape */
	if (c->write_failed || (c->unmounted && c->unmount_result))
		return (struct overall) { "NEED_RECOVERY", SEV_ERROR };

	if (c->dp_space == CONDITION_SPACE_NONE)
		return (struct overall) { "FULL", SEV_INFO };
	if (c->dp_space == CONDITION_SPACE_LESS)
		return (struct overall) { "METADATA_WRITABLE", SEV_INFO };
	if (c->lock == LOCKED_MAM || c->lock == PERMLOCKED_MAM || c->write_protect)
		return (struct overall) { "WRITE_PROTECTED", SEV_OK };
	return (struct overall) { "WRITABLE", SEV_OK };
}

/*
 * The kind of a cartridge by the two characters that end an 8 character barcode, which is
 * also how the kind the drive reported is named here. The values are those of the mode
 * page of the medium (tape_drivers.h).
 */
static const struct {
	const char *id;
	unsigned cart_type;
} formats[] = {
	{ "L1", 0x18 }, { "L2", 0x28 }, { "L3", 0x38 }, { "L4", 0x48 }, { "L5", 0x58 },
	{ "L6", 0x68 }, { "L7", 0x78 }, { "L8", 0x88 }, { "L9", 0x98 },
	{ "LT", 0x3C }, { "LU", 0x4C }, { "LV", 0x5C }, { "LW", 0x6C }, { "LX", 0x7C },
	{ "LY", 0x8C }, { "LZ", 0x9C },
	{ "JA", 0x91 }, { "JW", 0xA1 }, { "JJ", 0xB1 }, { "JR", 0xC1 }, { "JB", 0x92 },
	{ "JX", 0xA2 }, { "JC", 0x93 }, { "JY", 0xA3 }, { "JK", 0xB2 }, { "JD", 0x94 },
	{ "JZ", 0xA4 }, { "JL", 0xB3 }, { "JE", 0x95 }, { "JV", 0xA5 }, { "JM", 0xB4 },
	{ "JF", 0x96 },
};

#define DENSITY_M8 0x5D   /* an LTO7 cartridge that was initialized as type M */

/* What the drive said the cartridge is. NULL for a kind that has no name here. */
static const char *format_of_medium(unsigned cart_type, unsigned density)
{
	size_t i;

	if (cart_type == 0x78 && density == DENSITY_M8)
		return "M8";
	for (i = 0; i < sizeof(formats) / sizeof(formats[0]); i++)
		if (formats[i].cart_type == cart_type)
			return formats[i].id;
	return NULL;
}

/* A guess, good until a drive has seen the cartridge: a label can be wrong */
static const char *format_of_barcode(const char *barcode)
{
	size_t i;

	if (strlen(barcode) != 8)
		return NULL;
	if (! strcmp(barcode + 6, "M8"))
		return "M8";
	for (i = 0; i < sizeof(formats) / sizeof(formats[0]); i++)
		if (! strcmp(barcode + 6, formats[i].id))
			return formats[i].id;
	return NULL;
}

/*
 * A move or a mount of the cartridge with the drive, on a snapshot of both.
 * @param can_move  what library_can_move() says
 * @return 0 or a negative errno
 */
static int check_into_drive(const struct changer_tape *tape, const struct changer_drive *drive,
							bool mount, int can_move)
{
	if (tape->where == CHANGER_ELEMENT_DATA_TRANSFER) {
		/* In another drive: it goes back to storage first */
		if (tape->address != drive->address)
			return -EBUSY;
		/* In this one: there is nothing to move, and the changer is not needed */
		return mount ? 0 : -EEXIST;
	}
	if (tape->state == CHANGER_TAPE_MOVING || drive->full)
		return -EBUSY;
	/* From storage only: what is in the import/export station is imported first */
	if (tape->where != CHANGER_ELEMENT_STORAGE || tape->state != CHANGER_TAPE_AVAILABLE)
		return -EPERM;
	return can_move;
}

/* "actions": the operations that a rename would be taken for now */
static void text_drive_actions(struct text *t, const struct changer_drive *d, const struct drive *rec,
							   const struct changer_inventory *inv)
{
	const char *names[7];
	bool volume = d->full && d->barcode[0];

	names[0] = job_possible(d->serial, JOB_USE, NULL) ? "use" : NULL;
	names[1] = job_possible(d->serial, JOB_EXCLUDE, NULL) ? "exclude" : NULL;
	/* It can take a cartridge */
	names[2] = rec->used && ! d->full && library_can_move(inv) == 0 &&
		job_possible(d->serial, JOB_MOVE, NULL) ? "load" : NULL;
	/* The cartridge in it can be formatted; the text of the cartridge says whether it may */
	names[3] = volume && job_possible(d->serial, JOB_FORMAT, d->barcode) ? "format" : NULL;
	names[4] = volume && job_possible(d->serial, JOB_CHECK, d->barcode) ? "check" : NULL;
	names[5] = volume && job_possible(d->serial, JOB_ROLLBACK, d->barcode) ? "rollback" : NULL;
	names[6] = volume && job_possible(d->serial, JOB_UNFORMAT, d->barcode) ? "unformat" : NULL;
	json_names(t, "actions", names, 7);
}

static void text_tape_actions(struct text *t, const struct changer_tape *tape,
							  const struct changer_inventory *inv, const struct ltfs_condition *cond)
{
	const char *names[11] = { NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL };
	bool read_error = cond->media_observed.tv_sec && cond->read_errors;
	int can_move = library_can_move(inv);
	bool excluded = tape_is_excluded(tape), by_drive = false, busy;
	const struct changer_drive *d;
	struct drive *rec;
	size_t i;

	/* A barcode that two cartridges carry names neither of them */
	for (i = 0; i < inv->n_drives && tape->barcode[0] && tape->state != CHANGER_TAPE_DUPLICATE; i++) {
		d = &inv->drives[i];
		if (! d->serial[0] || ! drive_is_used(d->serial))
			continue;
		/* What is excluded goes into no drive; out of one it still does */
		if (! excluded && check_into_drive(tape, d, false, can_move) == 0 &&
			job_possible(d->serial, JOB_MOVE, tape->barcode))
			names[0] = "move";
		if (! excluded && check_into_drive(tape, d, true, can_move) == 0 &&
			job_possible(d->serial, JOB_MOUNT, tape->barcode))
			names[1] = "mount";
		/* Into the place of the cartridge that a drive holds */
		if (! excluded && can_move == 0 && d->full && d->barcode[0] &&
			tape->where == CHANGER_ELEMENT_STORAGE && tape->state == CHANGER_TAPE_AVAILABLE &&
			job_possible(d->serial, JOB_EXCHANGE, d->barcode))
			names[7] = "exchange";
		if (tape->where == CHANGER_ELEMENT_DATA_TRANSFER && tape->address == d->address) {
			if (job_possible(d->serial, JOB_UNMOUNT, tape->barcode))
				names[2] = "unmount";
			if (can_move == 0 && job_possible(d->serial, JOB_RETURN, tape->barcode))
				names[3] = "return";
			/* Not a cartridge with a read error: it is copied away, not used again */
			if (! read_error && job_possible(d->serial, JOB_FORMAT, tape->barcode))
				names[6] = "format";
			if (! read_error && job_possible(d->serial, JOB_CHECK, tape->barcode))
				names[8] = "check";
			if (! read_error && job_possible(d->serial, JOB_ROLLBACK, tape->barcode))
				names[9] = "rollback";
			if (! read_error && job_possible(d->serial, JOB_UNFORMAT, tape->barcode))
				names[10] = "unformat";
		}
	}
	/* Taken back into use: what a request left out, and what the barcode alone did */
	if (tape->barcode[0] && ! is_cleaning(tape) &&
		(tape_is_out(tape->barcode) || (tape_is_unsupported(tape->barcode, &by_drive) && ! by_drive)))
		names[4] = "use";
	/* Left out by a request: from a slot, and not under an operation */
	pthread_mutex_lock(&lib.lock);
	busy = lib.stop;
	for (rec = lib.drives; rec && ! busy; rec = rec->next)
		busy = drive_job_has(rec, tape->barcode);
	pthread_mutex_unlock(&lib.lock);
	if (! excluded && ! busy && tape->where != CHANGER_ELEMENT_DATA_TRANSFER &&
		tape->state != CHANGER_TAPE_DUPLICATE)
		names[5] = "exclude";
	json_names(t, "actions", names, 11);
}

static void text_library(struct text *t, const struct changer_inventory *inv)
{
	const char *names[1];
	unsigned jobs, volumes;
	bool stop;

	pthread_mutex_lock(&lib.lock);
	jobs = lib.jobs;
	volumes = lib.children;
	stop = lib.stop;
	pthread_mutex_unlock(&lib.lock);

	json_open(t, NULL);
	json_int(t, "schema", TEXT_SCHEMA);
	json_overall(t, library_overall(inv));
	json_str(t, "serial", inv->info.serial_number);

	json_open(t, "altfs");
	json_bool(t, "stopping", stop);
	json_int(t, "jobs", jobs);
	json_int(t, "volumes", volumes);
	names[0] = REFRESH;
	json_names(t, "actions", names, stop ? 0 : 1);
	json_close(t);

	json_open(t, "changer");
	json_str(t, "vendor", inv->info.vendor);
	json_str(t, "model", inv->info.model);
	json_str(t, "product_rev", inv->info.product_rev);
	json_bool(t, "ready", inv->ready);
	/* An EDEV_* code */
	if (inv->ready)
		json_null(t, "not_ready_reason");
	else
		json_int(t, "not_ready_reason", inv->not_ready_reason < 0 ? -inv->not_ready_reason : inv->not_ready_reason);
	json_bool(t, "stale", inv->stale);
	json_time(t, "inventory_time", &inv->inventory_time);
	json_int(t, "tapes", inv->n_tapes - inv->n_unlabeled);
	json_int(t, "unlabeled", inv->n_unlabeled);
	json_int(t, "drives", inv->n_drives);
	json_int(t, "storage_free", inv->storage_free);
	json_int(t, "storage_unusable", inv->storage_unusable);
	json_int(t, "ie_free", inv->ie_free);
	json_close(t);

	json_close(t);
	text_add(t, "\n");
}

static void text_checked(struct text *t, const struct drive *d);

static void text_drive(struct text *t, const struct changer_drive *d, const struct changer_inventory *inv)
{
	char devname[PATH_MAX], alert[17];
	struct drive rec;

	drive_snapshot(d->serial, &rec, devname, sizeof(devname));
	json_open(t, NULL);
	json_int(t, "schema", TEXT_SCHEMA);
	json_overall(t, drive_overall(d, &rec, inv));
	json_str(t, "serial", d->serial);

	json_open(t, "altfs");
	json_bool(t, "used", rec.used);
	json_str(t, "devname", devname);
	/* The operation that runs now, and how the one before ended (an LTFS error code, 0 is success) */
	json_str(t, "job", job_name(rec.job));
	json_str(t, "job_tape", rec.job_tape);
	json_str(t, "last_job", job_name(rec.last_job));
	json_str(t, "last_tape", rec.last_tape);
	if (rec.last_job)
		json_int(t, "last_result", rec.last_result);
	else
		json_null(t, "last_result");
	json_time(t, "last_finished", &rec.last_finished);
	/* The volume of the cartridge in the drive, and the process that serves it */
	json_str(t, "volume", volume_name(rec.volume));
	if (rec.child)
		json_int(t, "volume_pid", rec.child);
	else
		json_null(t, "volume_pid");
	text_checked(t, &rec);
	text_drive_actions(t, d, &rec, inv);
	json_close(t);

	json_open(t, "changer");
	json_int(t, "address", d->address);
	json_bool(t, "full", d->full);
	/* null with full: a cartridge without a barcode */
	json_str(t, "tape", d->full ? d->barcode : NULL);
	json_bool(t, "accessible", d->accessible);
	json_exception(t, d->exception, d->asc, d->ascq);
	json_close(t);

	/* What the drive said of itself after the last operation of this process on it, and
	 * what went wrong in it, here or under the process that served its volume */
	json_open(t, "device");
	json_time(t, "observed", &rec.dev_observed);
	if (rec.dev_observed.tv_sec) {
		snprintf(alert, sizeof(alert), "%016" PRIx64, rec.dev_alert);
		json_str(t, "tape_alert", alert);
		json_bool(t, "cleaning_requested", (rec.dev_alert & ALERT_CLEAN) != 0);
	} else {
		json_null(t, "tape_alert");
		json_null(t, "cleaning_requested");
	}
	if (rec.dev_error)
		json_int(t, "error", rec.dev_error);
	else
		json_null(t, "error");
	json_time(t, "error_time", &rec.dev_error_time);
	json_int(t, "read_errors", rec.dev_read_errors);
	json_time(t, "last_read_error", &rec.dev_last_read_error);
	json_close(t);

	json_close(t);
	text_add(t, "\n");
}

/* The operation that runs on the cartridge now, and the last one that ended, with its drive */
static const char *check_stage_name(enum ltfs_check_stage stage)
{
	static const char *const names[] = {
		[LTFS_CHECK_DONE] = "done", [LTFS_CHECK_LABELS] = "labels",
		[LTFS_CHECK_WORM_STATUS] = "worm_status", [LTFS_CHECK_WORM] = "worm",
		[LTFS_CHECK_EOD_RECOVERY] = "eod_recovery", [LTFS_CHECK_MOUNT] = "mount",
		[LTFS_CHECK_EOD_PRESENT] = "eod_present", [LTFS_CHECK_CAPTURE] = "capture",
		[LTFS_CHECK_TRAVERSE_IP] = "traverse_ip", [LTFS_CHECK_TRAVERSE_DP] = "traverse_dp",
		[LTFS_CHECK_FIND_IP] = "find_ip", [LTFS_CHECK_FIND_DP] = "find_dp",
		[LTFS_CHECK_NO_POINT] = "no_point", [LTFS_CHECK_MANY_POINTS] = "many_points",
		[LTFS_CHECK_READONLY] = "readonly", [LTFS_CHECK_APPEND_POSITION] = "append_position",
		[LTFS_CHECK_ROLLBACK_DP] = "rollback_dp", [LTFS_CHECK_ROLLBACK_IP] = "rollback_ip",
		[LTFS_CHECK_BAD_POINT] = "bad_point", [LTFS_CHECK_REMOUNT] = "remount",
	};

	return (size_t) stage < sizeof(names) / sizeof(names[0]) && names[stage] ? names[stage] : "unknown";
}

static const char *eod_name(int eod)
{
	return eod == EOD_GOOD ? "good" : eod == EOD_MISSING ? "missing" : NULL;
}

/*
 * "check": how the last check or rollback of the cartridge ended, in the drive that ran
 * it; null when none ran in this life of the mount. What the operation found is as
 * libaltfs reports it. The drive is a copy, or lib.lock is held.
 */
static void text_checked(struct text *t, const struct drive *d)
{
	const struct ltfs_check_result *r;

	if (! d || ! d->checked.job) {
		json_null(t, "check");
		return;
	}
	r = &d->checked.result;
	json_open(t, "check");
	json_str(t, "operation", job_name(d->checked.job));
	json_str(t, "tape", d->checked.tape);
	json_str(t, "drive", d->serial);
	json_int(t, "result", d->checked.code);
	json_str(t, "verdict", r->verdict == LTFS_CHECK_CONSISTENT ? "consistent"
			 : r->verdict == LTFS_CHECK_CORRECTED ? "corrected" : "failed");
	json_str(t, "stage", check_stage_name(r->stage));
	if (d->checked.job == JOB_LIST) {
		/* The indexes themselves are in rollback-points of the drive */
		json_int(t, "points", d->checked.n_points);
	} else if (d->checked.job == JOB_ROLLBACK) {
		json_int(t, "generation", d->checked.opts.generation);
		json_bool(t, "erase_history", d->checked.opts.erase_history);
		json_bool(t, "dry_run", d->checked.opts.dry_run);
		json_bool(t, "current", r->current);
		if (d->checked.has_point)
			json_int(t, "point_generation", d->checked.point_generation);
		else
			json_null(t, "point_generation");
	} else {
		json_bool(t, "deep_recovery", d->checked.opts.deep_recovery);
		json_bool(t, "full_recovery", d->checked.opts.recover_blocks);
		json_bool(t, "eod_recovered", r->eod_recovered);
	}
	json_str(t, "lock", r->labels_read ? ltfs_condition_lock_name(r->volume_lock) : NULL);
	json_str(t, "eod_ip", eod_name(r->eod_ip));
	json_str(t, "eod_dp", eod_name(r->eod_dp));
	if (r->generation_before)
		json_int(t, "generation_before", r->generation_before);
	else
		json_null(t, "generation_before");
	if (r->generation_after)
		json_int(t, "generation_after", r->generation_after);
	else
		json_null(t, "generation_after");
	if (r->readonly_ip <= 0)
		json_int(t, "readonly_ip", -r->readonly_ip);
	else
		json_null(t, "readonly_ip");
	if (r->readonly_dp <= 0)
		json_int(t, "readonly_dp", -r->readonly_dp);
	else
		json_null(t, "readonly_dp");
	json_time(t, "finished", &d->checked.finished);
	json_close(t);
}

static void text_tape_job(struct text *t, const char *barcode)
{
	static const struct ltfs_timespec never;
	struct drive *d, *last = NULL, *checked = NULL;
	const char *job = "", *job_drive = "";

	pthread_mutex_lock(&lib.lock);
	for (d = lib.drives; d && barcode[0]; d = d->next) {
		if (drive_job_has(d, barcode)) {
			job = job_name(d->job);
			job_drive = d->serial;
		}
		if (d->last_job && (! strcmp(d->last_tape, barcode) || ! strcmp(d->last_other, barcode)) &&
			(! last || d->last_finished.tv_sec > last->last_finished.tv_sec ||
			 (d->last_finished.tv_sec == last->last_finished.tv_sec &&
			  d->last_finished.tv_nsec > last->last_finished.tv_nsec)))
			last = d;
		if (d->checked.job && ! strcmp(d->checked.tape, barcode) &&
			(! checked || d->checked.finished.tv_sec > checked->checked.finished.tv_sec ||
			 (d->checked.finished.tv_sec == checked->checked.finished.tv_sec &&
			  d->checked.finished.tv_nsec > checked->checked.finished.tv_nsec)))
			checked = d;
	}
	json_str(t, "job", job);
	json_str(t, "job_drive", job_drive);
	json_str(t, "last_job", last ? job_name(last->last_job) : NULL);
	json_str(t, "last_drive", last ? last->serial : NULL);
	if (last)
		json_int(t, "last_result", last->last_result);
	else
		json_null(t, "last_result");
	json_time(t, "last_finished", last ? &last->last_finished : &never);
	text_checked(t, checked);
	pthread_mutex_unlock(&lib.lock);
}

/*
 * The condition record of the cartridge, which the process that held the drive wrote.
 * All zero, which is "not observed", for a cartridge that was never in a drive of this mount.
 */
static void tape_condition(const char *barcode, enum volume volume, struct ltfs_condition *cond)
{
	char path[PATH_MAX];

	if (! condition_path(barcode, path, sizeof(path)) || ltfs_condition_read(path, cond) < 0)
		memset(cond, 0, sizeof(*cond));
	/* In service without a volume: the process ended without an unmount, and nobody has
	 * looked at the format since. The next mount does. What is known of the medium stays. */
	if (cond->in_service && volume == VOL_NONE)
		memset(&cond->format_observed, 0, sizeof(cond->format_observed));
}

/* What is worked out from more than one layer */
static void text_tape_judgments(struct text *t, const struct changer_tape *tape,
								const struct ltfs_condition *cond, bool unsupported)
{
	const char *reasons[4], *format;
	unsigned cart_type = 0, density = 0;

	/* The kind of the cartridge: what a drive said, and the barcode until one did */
	if (tape_kind(tape->barcode, &cart_type, &density)) {
		format = format_of_medium(cart_type, density);
		json_str(t, "format_id", format);
		json_str(t, "format_id_source", format ? "drive" : NULL);
	} else {
		format = format_of_barcode(tape->barcode);
		json_str(t, "format_id", format);
		json_str(t, "format_id_source", format ? "barcode" : NULL);
	}

	/* The label of the volume is of another cartridge than the barcode says. A label
	 * carries six characters. */
	if (cond->format_observed.tv_sec && ! cond->mount_result && cond->label_barcode[0] && tape->barcode[0])
		json_bool(t, "label_mismatch", strncmp(cond->label_barcode, tape->barcode, 6) != 0);
	/* Before a mount has read the label: the barcode that the format left in the
	 * cartridge memory, which every load reads */
	else if (cond->media_observed.tv_sec && cond->mam_barcode[0] && tape->barcode[0])
		json_bool(t, "label_mismatch", strncmp(cond->mam_barcode, tape->barcode, 6) != 0);
	else
		json_null(t, "label_mismatch");

	reasons[0] = tape->barcode[0] ? NULL : "unlabeled";
	reasons[1] = is_cleaning(tape) ? "cleaning" : NULL;
	/* No drive that this mount uses can handle a cartridge of this kind */
	reasons[2] = unsupported ? "unsupported" : NULL;
	/* A request took it out of use */
	reasons[3] = tape->barcode[0] && tape_is_out(tape->barcode) ? "user" : NULL;
	json_names(t, "excluded_reasons", reasons, 4);
}

/*
 * @param name  the name of the cartridge in the tree: its barcode, or unlabeled<n>, which
 *              is the rank by element address at this moment and changes with the inventory
 */
static void text_tape(struct text *t, const char *name, const struct changer_tape *tape,
					  const struct changer_inventory *inv)
{
	char mountpoint[PATH_MAX] = "", record[2048];
	struct ltfs_condition cond;
	bool read_only = false, unsupported;
	enum volume volume;

	volume = tape->where == CHANGER_ELEMENT_DATA_TRANSFER
		? volume_mode_of(tape->barcode, NULL, 0, &read_only) : VOL_NONE;
	tape_condition(tape->barcode, volume, &cond);
	/* A cleaning cartridge is of no kind that a drive handles as a volume */
	unsupported = tape->barcode[0] && ! is_cleaning(tape) && tape_is_unsupported(tape->barcode, NULL);

	json_open(t, NULL);
	json_int(t, "schema", TEXT_SCHEMA);
	json_overall(t, tape_overall(tape, &cond, unsupported || (tape->barcode[0] && tape_is_out(tape->barcode))));
	json_str(t, "name", name);
	json_bool(t, "name_is_stable", tape->barcode[0] != '\0');
	json_str(t, "barcode", tape->barcode);

	json_open(t, "altfs");
	/* Where the files are, while the volume is mounted */
	json_str(t, "volume", volume_name(volume));
	if (volume == VOL_MOUNTED)
		snprintf(mountpoint, sizeof(mountpoint), "%s/%s", lib.mountpoint, tape->barcode);
	json_str(t, "mountpoint", mountpoint);
	/* Read-only on request, or because a read of the cartridge failed once */
	json_str(t, "mount_mode", volume == VOL_NONE ? NULL : read_only ? "ro" : "rw");
	text_tape_job(t, tape->barcode);
	text_tape_judgments(t, tape, &cond, unsupported);
	text_tape_actions(t, tape, inv, &cond);
	json_close(t);

	json_open(t, "changer");
	json_str(t, "where", where_name(tape->where));
	json_int(t, "address", tape->address);
	json_str(t, "drive", drive_of(tape, inv));
	json_str(t, "state", changer_tape_state_name(tape->state));
	if (tape->home)
		json_int(t, "home", tape->home);
	else
		json_null(t, "home");
	json_exception(t, tape->state == CHANGER_TAPE_NOT_ACCESSIBLE, tape->asc, tape->ascq);
	json_str(t, "raw_volume_tag", tape->barcode[0] ? NULL : tape->raw_voltag);
	json_time(t, "first_seen", &tape->first_seen);
	json_time(t, "last_seen", &tape->last_seen);
	json_close(t);

	/* "ltfsformat" and "media" */
	ltfs_condition_print(record, sizeof(record), &cond);
	json_sep(t);
	text_add(t, "%s", record);
	json_close(t);
	text_add(t, "\n");
}

/*
 * Make the text of a file from one snapshot of the tables.
 * @return 0, -ENOENT when the object is gone, or another negative errno
 */
static int make_text_once(const struct where *w, struct text *t)
{
	struct changer_inventory inv;
	struct drive *d;
	size_t i, first_unlabeled;
	char name[32];
	bool found = false;
	long n;

	if (changer_inventory(lib.ch, &inv) < 0)
		return -EIO;
	first_unlabeled = inv.n_tapes - inv.n_unlabeled;
	drives_records_read();

	switch (w->node) {
		case NODE_LIBRARY_STATUS:
			text_library(t, &inv);
			found = true;
			break;
		case NODE_TAPES_LIST:
			for (i = 0; i < first_unlabeled; i++)
				if (! tape_is_excluded(&inv.tapes[i]))
					text_tape(t, inv.tapes[i].barcode, &inv.tapes[i], &inv);
			found = true;
			break;
		case NODE_EXCLUDED_TAPES_LIST:
			for (i = 0; i < first_unlabeled; i++)
				if (tape_is_excluded(&inv.tapes[i]))
					text_tape(t, inv.tapes[i].barcode, &inv.tapes[i], &inv);
			for (i = 0; i < inv.n_unlabeled; i++) {
				snprintf(name, sizeof(name), UNLABELED "%zu", i);
				text_tape(t, name, &inv.tapes[first_unlabeled + i], &inv);
			}
			found = true;
			break;
		case NODE_DRIVES_LIST:
		case NODE_EXCLUDED_DRIVES_LIST:
			/* A drive the changer cannot name (no DVCID) is in no list */
			for (i = 0; i < inv.n_drives; i++)
				if (inv.drives[i].serial[0] &&
					drive_is_used(inv.drives[i].serial) == (w->node == NODE_DRIVES_LIST))
					text_drive(t, &inv.drives[i], &inv);
			found = true;
			break;
		case NODE_DRIVE_POINTS:
			/* Empty until a list has run on the drive */
			pthread_mutex_lock(&lib.lock);
			d = drive_record(w->drive, false);
			if (d && d->points)
				text_add(t, "%s", d->points);
			found = d != NULL;
			pthread_mutex_unlock(&lib.lock);
			break;
		case NODE_DRIVE_STATUS:
		case NODE_EXCLUDED_DRIVE:
			for (i = 0; i < inv.n_drives && ! found; i++) {
				if (inv.drives[i].serial[0] && ! strcmp(inv.drives[i].serial, w->drive)) {
					text_drive(t, &inv.drives[i], &inv);
					found = true;
				}
			}
			break;
		case NODE_EXCLUDED_TAPE:
			n = unlabeled_number(w->tape);
			if (n >= 0 && (size_t) n < inv.n_unlabeled) {
				text_tape(t, w->tape, &inv.tapes[first_unlabeled + n], &inv);
				found = true;
			}
			for (i = 0; n < 0 && i < first_unlabeled; i++) {
				if (! strcmp(inv.tapes[i].barcode, w->tape) && tape_is_excluded(&inv.tapes[i])) {
					text_tape(t, w->tape, &inv.tapes[i], &inv);
					found = true;
				}
			}
			break;
		case NODE_TAPE:
		case NODE_DRIVE_TAPE:
		case NODE_IE_TAPE:
			/* The same text under every name of the cartridge. Two cartridges with one
			 * barcode are two lines. */
			for (i = 0; i < first_unlabeled; i++) {
				if (! strcmp(inv.tapes[i].barcode, w->tape) &&
					(w->node != NODE_TAPE || ! tape_is_excluded(&inv.tapes[i]))) {
					text_tape(t, w->tape, &inv.tapes[i], &inv);
					found = true;
				}
			}
			break;
		default:
			break;
	}

	changer_inventory_free(&inv);

	if (! found)
		return -ENOENT;
	return t->failed ? -ENOMEM : 0;
}

/*
 * A text is of one moment. It is made from the tables of the changer and from the state
 * of the operations, which are read one after the other: when an operation started or
 * ended in between, the text would say that the operation is over and show the cartridge
 * where it was before. Such a text is made again.
 */
static int make_text(const struct where *w, struct text *t)
{
	unsigned before, after, tries = 0;
	int ret;

	do {
		pthread_mutex_lock(&lib.lock);
		before = lib.job_changes;
		pthread_mutex_unlock(&lib.lock);
		t->len = 0;
		t->failed = false;
		ret = make_text_once(w, t);
		pthread_mutex_lock(&lib.lock);
		after = lib.job_changes;
		pthread_mutex_unlock(&lib.lock);
	} while (before != after && ++tries < 8);
	return ret;
}

/* Reads are for root and for the user who mounted the library */
static bool caller_is_admin(void)
{
	struct fuse_context *ctx = fuse_get_context();

	return ctx && (ctx->uid == 0 || ctx->uid == lib.owner);
}

static int library_getattr(const char *path, struct stat *st)
{
	struct where w;

	resolve(path, &w);
	if (! node_exists(&w))
		return -ENOENT;
	/* The directory of a volume that no file system is mounted on yet, or any more */
	if (w.node == NODE_VOLUME_INSIDE)
		return -ENXIO;

	memset(st, 0, sizeof(*st));
	st->st_uid = lib.owner;
	st->st_gid = lib.group;
	st->st_atime = st->st_mtime = st->st_ctime = time(NULL);
	if (IS_DIR(w.node)) {
		st->st_mode = S_IFDIR | 0755;
		st->st_nlink = 2;
	} else {
		/* The size is not known before the file is opened: it is read with direct I/O.
		 * A cartridge is the target of a rename: mv asks before it replaces a file that
		 * its user cannot write, so these carry the write bit. Nothing can be written. */
		st->st_mode = S_IFREG |
			(IS_REQUEST(w.node) ? 0200 : w.node == NODE_TAPE || w.node == NODE_DRIVE_TAPE || w.node == NODE_IE_TAPE ||
			 w.node == NODE_EXCLUDED_TAPE ? 0600 : 0400);
		st->st_nlink = 1;
	}
	return 0;
}

static int library_readdir(const char *path, void *buf, fuse_fill_dir_t filler, off_t offset,
						   struct fuse_file_info *fi)
{
	struct changer_inventory inv;
	struct where w;
	const char *last = "";
	char unlabeled[32];
	size_t i, first_unlabeled;
	struct drive *d;
	(void) offset;
	(void) fi;

	resolve(path, &w);
	if (! node_exists(&w))
		return -ENOENT;
	if (w.node == NODE_VOLUME || w.node == NODE_VOLUME_INSIDE)
		return -ENXIO;
	if (! IS_DIR(w.node))
		return -ENOTDIR;

	filler(buf, ".", NULL, 0);
	filler(buf, "..", NULL, 0);

	if (w.node == NODE_ROOT) {
		filler(buf, LIBRARY, NULL, 0);
		filler(buf, "tapes", NULL, 0);
		filler(buf, "drives", NULL, 0);
		filler(buf, "ie-slot", NULL, 0);
		filler(buf, "excluded", NULL, 0);
		pthread_mutex_lock(&lib.lock);
		for (d = lib.drives; d; d = d->next)
			if (d->volume != VOL_NONE)
				filler(buf, d->vol_tape, NULL, 0);
		pthread_mutex_unlock(&lib.lock);
		return 0;
	}
	if (w.node == NODE_EXCLUDED) {
		filler(buf, "tapes", NULL, 0);
		filler(buf, "drives", NULL, 0);
		return 0;
	}
	if (w.node == NODE_LIBRARY) {
		filler(buf, STATUS, NULL, 0);
		return 0;
	}

	if (changer_inventory(lib.ch, &inv) < 0)
		return -EIO;
	first_unlabeled = inv.n_tapes - inv.n_unlabeled;

	switch (w.node) {
		case NODE_TAPES:
		case NODE_IE:
			if (w.node == NODE_TAPES)
				filler(buf, LIST, NULL, 0);
			for (i = 0; i < first_unlabeled; i++) {
				if (w.node == NODE_IE && inv.tapes[i].where != CHANGER_ELEMENT_IMPORT_EXPORT)
					continue;
				/* tapes/ has the cartridges that the mount uses */
				if (w.node == NODE_TAPES && tape_is_excluded(&inv.tapes[i]))
					continue;
				/* Sorted by barcode: the cartridges that share one are neighbors */
				if (strcmp(inv.tapes[i].barcode, last))
					filler(buf, inv.tapes[i].barcode, NULL, 0);
				last = inv.tapes[i].barcode;
			}
			break;
		case NODE_EXCLUDED_TAPES:
			filler(buf, LIST, NULL, 0);
			for (i = 0; i < first_unlabeled; i++) {
				if (tape_is_excluded(&inv.tapes[i]) && strcmp(inv.tapes[i].barcode, last))
					filler(buf, inv.tapes[i].barcode, NULL, 0);
				last = inv.tapes[i].barcode;
			}
			for (i = 0; i < inv.n_unlabeled; i++) {
				snprintf(unlabeled, sizeof(unlabeled), UNLABELED "%zu", i);
				filler(buf, unlabeled, NULL, 0);
			}
			break;
		case NODE_DRIVES:
		case NODE_EXCLUDED_DRIVES:
			filler(buf, LIST, NULL, 0);
			for (i = 0; i < inv.n_drives; i++)
				if (inv.drives[i].serial[0] &&
					drive_is_used(inv.drives[i].serial) == (w.node == NODE_DRIVES))
					filler(buf, inv.drives[i].serial, NULL, 0);
			break;
		case NODE_DRIVE_DIR:
			filler(buf, STATUS, NULL, 0);
			filler(buf, FORMAT, NULL, 0);
			filler(buf, UNFORMAT, NULL, 0);
			filler(buf, CHECK, NULL, 0);
			filler(buf, ROLLBACK, NULL, 0);
			filler(buf, POINTS, NULL, 0);
			for (i = 0; i < inv.n_drives; i++)
				if (! strcmp(inv.drives[i].serial, w.drive) && inv.drives[i].full && inv.drives[i].barcode[0])
					filler(buf, inv.drives[i].barcode, NULL, 0);
			break;
		default:
			break;
	}

	changer_inventory_free(&inv);
	return 0;
}

static int library_open(const char *path, struct fuse_file_info *fi)
{
	struct where w;
	struct text *t;
	int ret;

	resolve(path, &w);
	if (w.node == NODE_NONE)
		return -ENOENT;
	if (w.node == NODE_VOLUME_INSIDE)
		return node_exists(&w) ? -ENXIO : -ENOENT;
	if (IS_DIR(w.node))
		return -EISDIR;
	if (! caller_is_admin())
		return -EACCES;
	/* The files that are written: each write is a request, and there is nothing to read */
	if (IS_REQUEST(w.node)) {
		if (! node_exists(&w))
			return -ENOENT;
		if ((fi->flags & O_ACCMODE) == O_RDONLY)
			return -EACCES;
		/* The path may be gone from a write: the handle says which drive */
		t = calloc(1, sizeof(*t));
		if (t)
			t->buf = strdup(w.drive);
		if (! t || ! t->buf) {
			free(t);
			return -ENOMEM;
		}
		t->request = true;
		t->node = w.node;
		fi->fh = (uint64_t) (uintptr_t) t;
		fi->direct_io = 1;
		return 0;
	}
	if ((fi->flags & O_ACCMODE) != O_RDONLY)
		return -EPERM;

	t = calloc(1, sizeof(*t));
	if (! t)
		return -ENOMEM;
	ret = make_text(&w, t);
	if (ret < 0) {
		free(t->buf);
		free(t);
		return ret;
	}

	fi->fh = (uint64_t) (uintptr_t) t;
	fi->direct_io = 1;
	return 0;
}

/* A move or a mount of a cartridge with a drive: the checks, on the tables as they are now */
static int rename_into_drive(const char *barcode, const char *serial, enum job job)
{
	struct changer_drive drive;
	struct changer_tape tape;
	int ret;

	if (! drive_is_used(serial) || changer_find_drive(lib.ch, serial, &drive) < 0)
		return -ENOENT;
	ret = changer_find_tape(lib.ch, barcode, &tape);
	if (ret == -LTFS_BARCODE_AMBIGUOUS)
		return -ENOTUNIQ;
	if (ret < 0)
		return -ENOENT;
	ret = check_into_drive(&tape, &drive, job == JOB_MOUNT, library_can_move_now());
	if (ret < 0)
		return ret;
	return job_start(serial, job, barcode);
}

/* drives/<serial>/<old> to drives/<serial>/<new>: the checks, on the tables as they are now */
static int rename_exchange(const char *old, const char *next, const char *serial)
{
	static pthread_mutex_t request_lock = PTHREAD_MUTEX_INITIALIZER;
	struct changer_tape tape;
	struct drive *d, *other;
	int ret;

	ret = changer_find_tape(lib.ch, next, &tape);
	if (ret == -LTFS_BARCODE_AMBIGUOUS)
		return -ENOTUNIQ;
	if (ret < 0 || tape_is_excluded(&tape))
		return -ENOENT;
	if (tape.where == CHANGER_ELEMENT_DATA_TRANSFER || tape.state == CHANGER_TAPE_MOVING)
		return -EBUSY;
	/* From storage only, as with a move */
	if (tape.where != CHANGER_ELEMENT_STORAGE || tape.state != CHANGER_TAPE_AVAILABLE)
		return -EPERM;
	ret = library_can_move_now();
	if (ret < 0)
		return ret;

	pthread_mutex_lock(&request_lock);
	pthread_mutex_lock(&lib.lock);
	d = drive_record(serial, false);
	ret = ! d ? -ENOENT : d->job ? -EBUSY : 0;
	for (other = lib.drives; other && ret == 0; other = other->next)
		if (drive_job_has(other, next))
			ret = -EBUSY;
	if (ret == 0)
		snprintf(d->job_other, sizeof(d->job_other), "%s", next);
	pthread_mutex_unlock(&lib.lock);
	if (ret == 0) {
		ret = job_start(serial, JOB_EXCHANGE, old);
		if (ret < 0) {
			pthread_mutex_lock(&lib.lock);
			if (! d->job)
				d->job_other[0] = '\0';
			pthread_mutex_unlock(&lib.lock);
		}
	}
	pthread_mutex_unlock(&request_lock);
	return ret;
}

/*
 * An operation. The names say what is asked for; nothing is renamed. The call returns
 * when the request is accepted, and the object moves when the operation has ended well.
 */
static int library_rename(const char *from, const char *to)
{
	struct where f, t;
	int ret;

	resolve(from, &f);
	resolve(to, &t);
	if (! caller_is_admin())
		return node_exists(&f) ? -EACCES : -ENOENT;
	/* An operation: the names are checked against what the changer says now */
	ret = library_refresh();
	drives_records_read();
	if (! node_exists(&f))
		return -ENOENT;

	/*
	 * The operation that does nothing more than that. A cartridge that was put in at the
	 * panel has no name here until an operation has asked the changer, and no operation
	 * can name it before that.
	 */
	if (f.node == NODE_LIBRARY_STATUS && t.node == NODE_LIBRARY_REFRESH)
		return ret == 0 ? 0 : ret == -LTFS_CHANGER_NOT_READY ? -EAGAIN : -EIO;

	if (f.node == NODE_EXCLUDED_DRIVE && t.node == NODE_DRIVE_DIR)
		return strcmp(f.drive, t.drive) ? -EINVAL : job_start(f.drive, JOB_USE, NULL);
	if (f.node == NODE_DRIVE_DIR && t.node == NODE_EXCLUDED_DRIVE)
		return strcmp(f.drive, t.drive) ? -EINVAL : job_start(f.drive, JOB_EXCLUDE, NULL);
	if (f.node == NODE_EXCLUDED_TAPE && t.node == NODE_TAPE)
		return strcmp(f.tape, t.tape) ? -EINVAL : tape_use(f.tape);
	if (f.node == NODE_TAPE && t.node == NODE_EXCLUDED_TAPE)
		return strcmp(f.tape, t.tape) ? -EINVAL : tape_exclude(f.tape);
	if (f.node == NODE_TAPE && t.node == NODE_DRIVE_TAPE) {
		if (! strcmp(t.tape, MOUNT))
			return rename_into_drive(f.tape, t.drive, JOB_MOUNT);
		return strcmp(f.tape, t.tape) ? -EPERM : rename_into_drive(f.tape, t.drive, JOB_MOVE);
	}
	/* The source exists from here: the drive is used and holds this cartridge */
	if (f.node == NODE_DRIVE_TAPE && t.node == NODE_TAPE) {
		if (strcmp(f.tape, t.tape))
			return -EINVAL;
		ret = library_can_move_now();
		return ret < 0 ? ret : job_start(f.drive, JOB_RETURN, f.tape);
	}
	if (f.node == NODE_DRIVE_TAPE && t.node == NODE_DRIVE_TAPE && ! strcmp(f.drive, t.drive)) {
		if (! strcmp(t.tape, MOUNT))
			return rename_into_drive(f.tape, f.drive, JOB_MOUNT);
		if (! strcmp(t.tape, UNMOUNT))
			return job_start(f.drive, JOB_UNMOUNT, f.tape);
		/* Another cartridge in the place of this one */
		if (strcmp(f.tape, t.tape))
			return rename_exchange(f.tape, t.tape, f.drive);
	}
	return -EPERM;
}

/* The densities that a request can name: of the cartridges that take more than one */
static int density_of_name(const char *name)
{
	static const struct { const char *name; int code; } densities[] = {
		{ "J4", TC_DC_JAG4 }, { "J5", TC_DC_JAG5 }, { "J5A", TC_DC_JAG5A },
		{ "J6", TC_DC_JAG6 }, { "J7", TC_DC_JAG7 },
	};
	size_t i;

	for (i = 0; i < sizeof(densities) / sizeof(densities[0]); i++)
		if (! strcmp(name, densities[i].name))
			return densities[i].code;
	return -1;
}

static const char *request_space(const char *p)
{
	while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')
		p++;
	return p;
}

/* A JSON string at p. @return the place after it, NULL when it is none or does not fit */
static const char *request_string(const char *p, char *out, size_t size)
{
	size_t n = 0;

	if (*p++ != '"')
		return NULL;
	while (*p && *p != '"') {
		char c = *p++;

		if ((unsigned char) c < 0x20)
			return NULL;
		if (c == '\\') {
			switch (*p++) {
				case '"':  c = '"'; break;
				case '\\': c = '\\'; break;
				case '/':  c = '/'; break;
				case 'n':  c = '\n'; break;
				case 't':  c = '\t'; break;
				default:   return NULL;
			}
		}
		if (n + 1 >= size)
			return NULL;
		out[n++] = c;
	}
	if (*p != '"')
		return NULL;
	out[n] = '\0';
	return p + 1;
}

/*
 * A request is one JSON object with members that are strings, numbers or true and false:
 *     {"tape":"<BARCODE>","volume_name":"...","force":true}
 * A member that is not known is an error: nothing is formatted on a guess.
 * @return 0 or -EINVAL
 */
static int format_parse(const char *p, bool unformat, char *tape, size_t tape_size, struct format_opts *o)
{
	char key[32], word[16];
	bool flag, *target;
	char *end;

	memset(o, 0, sizeof(*o));
	tape[0] = '\0';
	p = request_space(p);
	if (*p++ != '{')
		return -EINVAL;
	p = request_space(p);
	while (*p != '}') {
		p = request_string(p, key, sizeof(key));
		if (! p)
			return -EINVAL;
		p = request_space(p);
		if (*p++ != ':')
			return -EINVAL;
		p = request_space(p);

		if (! strcmp(key, "tape")) {
			p = request_string(p, tape, tape_size);
		} else if (unformat) {
			/* Nothing is made, so nothing but how the old volume goes */
			target = ! strcmp(key, "long_wipe") ? &o->long_wipe
				: ! strcmp(key, "destructive") ? &o->destructive : NULL;
			if (! target)
				return -EINVAL;
			flag = ! strncmp(p, "true", 4);
			if (! flag && strncmp(p, "false", 5))
				return -EINVAL;
			*target = flag;
			p += flag ? 4 : 5;
		} else if (! strcmp(key, "volume_name")) {
			p = request_string(p, o->volume_name, sizeof(o->volume_name));
		} else if (! strcmp(key, "rules")) {
			p = request_string(p, o->rules, sizeof(o->rules));
		} else if (! strcmp(key, "density")) {
			p = request_string(p, word, sizeof(word));
			if (p && (o->density = density_of_name(word)) < 0)
				return -EINVAL;
		} else if (! strcmp(key, "blocksize")) {
			if (*p < '0' || *p > '9')
				return -EINVAL;
			o->blocksize = strtoul(p, &end, 10);
			if (! o->blocksize)
				return -EINVAL;
			p = end;
		} else {
			target = ! strcmp(key, "force") ? &o->force
				: ! strcmp(key, "no_compression") ? &o->no_compression
				: ! strcmp(key, "keep_capacity") ? &o->keep_capacity
				: ! strcmp(key, "destructive") ? &o->destructive : NULL;
			if (! target)
				return -EINVAL;
			flag = ! strncmp(p, "true", 4);
			if (! flag && strncmp(p, "false", 5))
				return -EINVAL;
			*target = flag;
			p += flag ? 4 : 5;
		}
		if (! p)
			return -EINVAL;

		p = request_space(p);
		if (*p == ',')
			p = request_space(p + 1);
		else if (*p != '}')
			return -EINVAL;
	}
	p = request_space(p + 1);
	return *p || ! tape[0] ? -EINVAL : 0;
}

/*
 * A request to check or to roll back, a JSON object as for a format:
 *     {"tape":"<BARCODE>"[,"deep_recovery":true][,"full_recovery":true]}
 *     {"tape":"<BARCODE>","generation":<n>[,"erase_history":true][,"dry_run":true]}
 * A rollback has to say the generation.
 * @return 0 or -EINVAL
 */
static int check_parse(const char *p, bool rollback, char *tape, size_t tape_size, struct check_opts *o)
{
	char key[32];
	bool flag, *target;
	char *end;

	memset(o, 0, sizeof(*o));
	tape[0] = '\0';
	p = request_space(p);
	if (*p++ != '{')
		return -EINVAL;
	p = request_space(p);
	while (*p != '}') {
		p = request_string(p, key, sizeof(key));
		if (! p)
			return -EINVAL;
		p = request_space(p);
		if (*p++ != ':')
			return -EINVAL;
		p = request_space(p);

		if (! strcmp(key, "tape")) {
			p = request_string(p, tape, tape_size);
			if (! p)
				return -EINVAL;
		} else if (rollback && ! strcmp(key, "generation")) {
			unsigned long generation;

			if (*p < '0' || *p > '9')
				return -EINVAL;
			generation = strtoul(p, &end, 10);
			if (! generation || generation > UINT_MAX)
				return -EINVAL;
			o->generation = (unsigned int) generation;
			p = end;
		} else {
			if (rollback)
				target = ! strcmp(key, "erase_history") ? &o->erase_history
					: ! strcmp(key, "dry_run") ? &o->dry_run
					: ! strcmp(key, "list") ? &o->list : NULL;
			else
				target = ! strcmp(key, "deep_recovery") ? &o->deep_recovery
					: ! strcmp(key, "full_recovery") ? &o->full_recovery : NULL;
			if (! target)
				return -EINVAL;
			flag = ! strncmp(p, "true", 4);
			if (! flag && strncmp(p, "false", 5))
				return -EINVAL;
			*target = flag;
			p += flag ? 4 : 5;
		}

		p = request_space(p);
		if (*p == ',')
			p = request_space(p + 1);
		else if (*p != '}')
			return -EINVAL;
	}
	p = request_space(p + 1);
	if (*p || ! tape[0])
		return -EINVAL;
	/* A list goes nowhere: it takes no generation and none of the ways to go there */
	if (o->list)
		return o->generation || o->erase_history || o->dry_run ? -EINVAL : 0;
	return rollback && ! o->generation ? -EINVAL : 0;
}

/*
 * A request names the cartridge that it means: the one in the drive, or it is refused.
 * A cartridge with a read error is neither written nor repaired: its data is copied away
 * while it can be read, and the cartridge is not used again until it has left the library.
 * @return 0, or a negative errno
 */
static int request_check(const char *serial, const char *barcode)
{
	char record[PATH_MAX];
	struct ltfs_condition cond;
	struct changer_drive drive;

	/* An operation: checked against what the changer says now */
	library_refresh();
	drives_records_read();
	if (! drive_is_used(serial) || changer_find_drive(lib.ch, serial, &drive) < 0)
		return -ENOENT;
	if (! drive.full || ! drive.barcode[0] || strcmp(drive.barcode, barcode))
		return -ENOENT;
	if (condition_path(barcode, record, sizeof(record)) && ltfs_condition_read(record, &cond) == 0 &&
		cond.media_observed.tv_sec && cond.read_errors)
		return -EPERM;
	return 0;
}

static pthread_mutex_t request_lock = PTHREAD_MUTEX_INITIALIZER;

/*
 * drives/<serial>/check and drives/<serial>/rollback: one write is one request. The
 * write returns when the request is accepted; "check" in the texts of the drive and of
 * the cartridge tells what the operation found.
 */
static int check_request(const char *serial, bool rollback, const char *text)
{
	char barcode[CHANGER_VOLTAG_MAX + 1];
	struct check_opts opts;
	struct drive *d;
	int ret;

	ret = check_parse(text, rollback, barcode, sizeof(barcode), &opts);
	if (ret < 0)
		return ret;
	ret = request_check(serial, barcode);
	if (ret < 0)
		return ret;

	pthread_mutex_lock(&request_lock);
	pthread_mutex_lock(&lib.lock);
	d = drive_record(serial, false);
	ret = ! d ? -ENOENT : d->job ? -EBUSY : 0;
	if (ret == 0)
		d->check = opts;
	pthread_mutex_unlock(&lib.lock);
	if (ret == 0)
		ret = job_start(serial, opts.list ? JOB_LIST : rollback ? JOB_ROLLBACK : JOB_CHECK, barcode);
	pthread_mutex_unlock(&request_lock);
	return ret;
}

/*
 * drives/<serial>/format: one write is one request, a JSON object,
 *     {"tape":"<BARCODE>"[,"volume_name":"..."][,"force":true]...}
 * "tape" says which cartridge is meant: the one in the drive, or the request is refused.
 * The write returns when the request is accepted; the texts of the drive and of the
 * cartridge tell how the format went.
 */
static int format_request(const char *serial, bool unformat, const char *text)
{
	char barcode[CHANGER_VOLTAG_MAX + 1];
	struct format_opts opts;
	struct drive *d;
	int ret;

	ret = format_parse(text, unformat, barcode, sizeof(barcode), &opts);
	if (ret < 0)
		return ret;

	ret = request_check(serial, barcode);
	if (ret < 0)
		return ret;

	pthread_mutex_lock(&request_lock);
	pthread_mutex_lock(&lib.lock);
	d = drive_record(serial, false);
	ret = ! d ? -ENOENT : d->job ? -EBUSY : 0;
	if (ret == 0)
		d->format = opts;
	pthread_mutex_unlock(&lib.lock);
	if (ret == 0)
		ret = job_start(serial, unformat ? JOB_UNFORMAT : JOB_FORMAT, barcode);
	pthread_mutex_unlock(&request_lock);
	return ret;
}

static int library_write(const char *path, const char *buf, size_t size, off_t offset, struct fuse_file_info *fi)
{
	struct text *t = (struct text *) (uintptr_t) fi->fh;
	char text[512];
	int ret;
	(void) path;
	(void) offset;

	if (! t || ! t->request)
		return -EPERM;
	if (! caller_is_admin())
		return -EACCES;
	if (size >= sizeof(text))
		return -EINVAL;
	memcpy(text, buf, size);
	text[size] = '\0';
	if (t->node == NODE_DRIVE_FORMAT || t->node == NODE_DRIVE_UNFORMAT)
		ret = format_request(t->buf, t->node == NODE_DRIVE_UNFORMAT, text);
	else
		ret = check_request(t->buf, t->node == NODE_DRIVE_ROLLBACK, text);
	return ret < 0 ? ret : (int) size;
}

static int refuse(const char *path);

/* The shell truncates the file that it writes a request to */
static int library_truncate(const char *path, off_t size)
{
	struct where w;
	(void) size;

	resolve(path, &w);
	if (IS_REQUEST(w.node) && node_exists(&w))
		return caller_is_admin() ? 0 : -EACCES;
	return refuse(path);
}

/* Nothing is made here. Inside the directory of a volume the answer is the one every
 * access gets while no file system is mounted on it. */
static int refuse(const char *path)
{
	struct where w;

	resolve(path, &w);
	return (w.node == NODE_VOLUME || w.node == NODE_VOLUME_INSIDE) && node_exists(&w) ? -ENXIO : -EPERM;
}

static int library_mknod(const char *path, mode_t mode, dev_t dev)
{
	(void) mode;
	(void) dev;
	return refuse(path);
}

static int library_mkdir(const char *path, mode_t mode)
{
	(void) mode;
	return refuse(path);
}

static int library_read(const char *path, char *buf, size_t size, off_t offset, struct fuse_file_info *fi)
{
	struct text *t = (struct text *) (uintptr_t) fi->fh;
	(void) path;

	if (! t || t->request || offset < 0 || (size_t) offset >= t->len)
		return 0;
	if (size > t->len - (size_t) offset)
		size = t->len - (size_t) offset;
	memcpy(buf, t->buf + offset, size);
	return (int) size;
}

static int library_release(const char *path, struct fuse_file_info *fi)
{
	struct text *t = (struct text *) (uintptr_t) fi->fh;
	(void) path;

	if (t) {
		free(t->buf);
		free(t);
	}
	return 0;
}

/* How long the sums of statfs are good for while no operation ends: they cost a look at
 * the record of every cartridge, and a mounted volume changes its record on its own */
#define STATFS_AGE 5

/*
 * The root holds no data, and the volumes answer for themselves. What it reports is the
 * sum over the cartridges that this mount uses and whose capacity a drive has told: the
 * values of their records, as they were at the last mount or unmount. A cartridge that was
 * never mounted, or not since its last format, has no capacity yet and is not counted;
 * nothing is guessed from the kind of a cartridge, whose capacity is of its format.
 * Blocks are of 1 MiB, the unit of the records. Free is what is left on the counted
 * cartridges, and available is what is left on those that can be written now. No file
 * spans cartridges: the sums are not the size of what can be written in one piece.
 */
static int library_statfs(const char *path, struct statvfs *st)
{
	static pthread_mutex_t sum_lock = PTHREAD_MUTEX_INITIALIZER;
	static uint64_t total, left, writable;
	static time_t summed;
	static unsigned summed_at;
	struct changer_inventory inv;
	unsigned changes;
	struct ltfs_condition cond;
	const struct changer_tape *tape;
	enum volume volume;
	size_t i;
	(void) path;

	pthread_mutex_lock(&sum_lock);
	pthread_mutex_lock(&lib.lock);
	changes = lib.job_changes;
	pthread_mutex_unlock(&lib.lock);
	/* The records change where an operation ends */
	if ((changes != summed_at || time(NULL) - summed >= STATFS_AGE) && changer_inventory(lib.ch, &inv) == 0) {
		total = left = writable = 0;
		for (i = 0; i < inv.n_tapes - inv.n_unlabeled; i++) {
			tape = &inv.tapes[i];
			if (tape_is_excluded(tape) || tape->state == CHANGER_TAPE_DUPLICATE)
				continue;
			volume = tape->where == CHANGER_ELEMENT_DATA_TRANSFER
				? volume_mode_of(tape->barcode, NULL, 0, NULL) : VOL_NONE;
			tape_condition(tape->barcode, volume, &cond);
			if (! cond.media_observed.tv_sec || ! cond.capacity_known)
				continue;
			total += cond.total_dp;
			left += cond.remaining_dp;
			if (! strcmp(tape_overall(tape, &cond, false).status, "WRITABLE"))
				writable += cond.remaining_dp;
		}
		changer_inventory_free(&inv);
		summed = time(NULL);
		summed_at = changes;
	}
	memset(st, 0, sizeof(*st));
	st->f_bsize = st->f_frsize = 1024 * 1024;
	st->f_blocks = total;
	st->f_bfree = left;
	st->f_bavail = writable;
	st->f_namemax = 255;
	pthread_mutex_unlock(&sum_lock);
	return 0;
}

static int barcode_cmp(const void *key, const void *tape)
{
	return strcmp(key, ((const struct changer_tape *) tape)->barcode);
}

/*
 * Forget the cartridges that have left the library: the condition record, with the count
 * of the read errors in it, and what this mount decided. That is the one way a cartridge
 * with a read error gets back into use, and it takes a person to carry it out and in.
 *
 * This is called after a look at the changer and after an operation, and does nothing
 * unless the whole library was read since the last call.
 *
 * A cartridge is gone when the tables are sound and it is in none of the elements:
 * storage, drives, import/export. While the changer does not answer, or its tables could
 * not be rebuilt, nothing is forgotten. Records that an earlier life of the mount left
 * for a cartridge that is not there now go the same way.
 */
static void records_sweep(void)
{
	static pthread_mutex_t sweep_lock = PTHREAD_MUTEX_INITIALIZER;
	static struct ltfs_timespec swept;
	struct ltfs_timespec read_at;
	struct changer_inventory inv;
	struct tape_rec *r, **link;
	char path[PATH_MAX], barcode[CHANGER_VOLTAG_MAX + 1];
	struct dirent *e;
	size_t i, labeled, len;
	DIR *dir;

	/* A cartridge leaves the tables only when the whole library is read again */
	pthread_mutex_lock(&sweep_lock);
	changer_inventory_time(lib.ch, &read_at);
	if ((read_at.tv_sec == swept.tv_sec && read_at.tv_nsec == swept.tv_nsec) ||
		changer_inventory(lib.ch, &inv) < 0) {
		pthread_mutex_unlock(&sweep_lock);
		return;
	}
	labeled = inv.n_tapes - inv.n_unlabeled;
	/* Tables in doubt: looked at again when they are read the next time */
	if (! inv.ready || inv.stale) {
		changer_inventory_free(&inv);
		pthread_mutex_unlock(&sweep_lock);
		return;
	}

	/* The labeled cartridges are sorted by barcode */
#define IN_LIBRARY(name) (bsearch((name), inv.tapes, labeled, sizeof(inv.tapes[0]), barcode_cmp) != NULL)
	pthread_mutex_lock(&lib.lock);
	for (i = 0; i < TAPE_BUCKETS; i++) {
		for (link = &lib.tapes[i]; (r = *link) != NULL; ) {
			if (IN_LIBRARY(r->barcode)) {
				link = &r->next;
			} else {
				*link = r->next;
				free(r);
			}
		}
	}
	pthread_mutex_unlock(&lib.lock);

	dir = lib.state_dir ? opendir(lib.state_dir) : NULL;
	while (dir && (e = readdir(dir)) != NULL) {
		len = strlen(e->d_name);
		if (len <= 5 || len - 5 >= sizeof(barcode) || strcmp(e->d_name + len - 5, ".cond"))
			continue;
		memcpy(barcode, e->d_name, len - 5);
		barcode[len - 5] = '\0';
		if (IN_LIBRARY(barcode) || ! condition_path(barcode, path, sizeof(path)))
			continue;
		if (unlink(path) == 0)
			ltfsmsg(AFS0170I, barcode);
	}
	if (dir)
		closedir(dir);
#undef IN_LIBRARY

	swept = inv.inventory_time;
	changer_inventory_free(&inv);
	pthread_mutex_unlock(&sweep_lock);
}

/*
 * Bring the tables in line with the changer before a request is checked against them.
 * This is the start of an operation and of nothing else: a read of the tree sends no
 * command and returns the tables as they were committed last, and no thread watches the
 * changer. The device keeps what was done at its panel as a unit attention for the next
 * command, so the first operation after a change finds out and reads the tables again.
 */
static int library_refresh(void)
{
	int ret = changer_refresh_inventory(lib.ch);

	records_sweep();
	return ret;
}

static void library_destroy(void *data)
{
	struct drive *d;
	(void) data;

	/* No new operation from here, and those that run are waited for */
	pthread_mutex_lock(&lib.lock);
	lib.stop = true;
	while (lib.jobs)
		pthread_cond_wait(&lib.job_cond, &lib.lock);
	/*
	 * The file system of the library is gone from the tree by now, and those of the
	 * volumes went with it. Each child writes its index and ends; the signal is for one
	 * that is kept by an open file.
	 */
	for (d = lib.drives; d; d = d->next)
		if (d->child)
			kill(d->child, SIGTERM);
	while (lib.children)
		pthread_cond_wait(&lib.child_cond, &lib.lock);
	for (d = lib.drives; d; d = d->next) {
		d->volume = VOL_NONE;
		d->vol_tape[0] = '\0';
	}
	pthread_mutex_unlock(&lib.lock);

	/*
	 * The cartridges go back to storage: a drive that keeps one is not cleaned by the
	 * library, and nobody is here to return it later. No operation runs any more, so the
	 * list is read without the lock. A cartridge without a barcode is left alone, and a
	 * return that fails leaves the cartridge in its drive.
	 */
	for (d = lib.drives; d; d = d->next) {
		struct changer_drive drive;
		int ret;

		if (! d->used || ! d->vol || changer_find_drive(lib.ch, d->serial, &drive) < 0 ||
			! drive.full || ! drive.barcode[0])
			continue;
		/* A changer that does not answer is not waited for at the end: the cartridge
		 * stays loaded in its drive */
		ret = library_can_move_now() == 0 ? 0 : -LTFS_DEVICE_UNREADY;
		if (ret == 0)
			ret = ltfs_release_medium(d->vol);
		if (ret == 0)
			ret = changer_return(lib.ch, d->serial);
		if (ret < 0)
			ltfsmsg(AFS0181W, drive.barcode, d->serial, ret);
		else
			ltfsmsg(AFS0180I, drive.barcode, d->serial);
	}
}

static struct fuse_operations library_ops = {
	.destroy = library_destroy,
	.getattr = library_getattr,
	.readdir = library_readdir,
	.open    = library_open,
	.mknod   = library_mknod,
	.mkdir   = library_mkdir,
	.rename  = library_rename,
	.read    = library_read,
	.write   = library_write,
	.truncate = library_truncate,
	.release = library_release,
	.statfs  = library_statfs,
	/* A rename that is an operation replaces the name of a cartridge. A file that is open
	 * then (altfs mounts with hard_remove) is still read and released: by its handle. */
	.flag_nullpath_ok = 1,
};

/*
 * The decisions that requests made and that outlive the mount: which drives are used, and
 * which cartridges are left out. One JSON object on a line, in the state directory of the
 * library. What the mount works out by itself is not here.
 */
#define DECISIONS_FILE "decisions.jsonl"

static void decisions_save(void)
{
	static pthread_mutex_t save_lock = PTHREAD_MUTEX_INITIALIZER;
	char path[PATH_MAX], tmp[PATH_MAX];
	struct text t = { NULL, 0, 0, false, false };
	struct tape_out *o;
	struct drive *d;
	int fd, err = 0;

	if (! lib.state_dir ||
		(size_t) snprintf(path, sizeof(path), "%s/%s", lib.state_dir, DECISIONS_FILE) >= sizeof(path) ||
		(size_t) snprintf(tmp, sizeof(tmp), "%s.tmp", path) >= sizeof(tmp))
		return;

	pthread_mutex_lock(&save_lock);
	text_add(&t, "{\"schema\":1}\n");
	pthread_mutex_lock(&lib.lock);
	for (d = lib.drives; d; d = d->next)
		if (d->decided)
			text_add(&t, "{\"drive\":\"%s\",\"used\":%s}\n", d->serial, d->wanted ? "true" : "false");
	for (o = lib.tapes_out; o; o = o->next)
		text_add(&t, "{\"tape\":\"%s\",\"excluded\":true}\n", o->barcode);
	pthread_mutex_unlock(&lib.lock);

	if (t.failed) {
		err = ENOMEM;
	} else {
		fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, S_IRUSR | S_IWUSR | S_IRGRP);
		if (fd < 0) {
			err = errno;
		} else {
			if (write(fd, t.buf, t.len) != (ssize_t) t.len || fsync(fd) < 0)
				err = errno ? errno : EIO;
			close(fd);
			if (! err && rename(tmp, path) < 0)
				err = errno;
			if (err)
				unlink(tmp);
		}
	}
	if (err)
		ltfsmsg(AFS0193W, path, err);
	free(t.buf);
	pthread_mutex_unlock(&save_lock);
}

/* At the start, before a drive is opened. A line that is not understood is passed over. */
static void decisions_load(void)
{
	char path[PATH_MAX], line[256], name[CHANGER_VOLTAG_MAX + 1], value[8];
	struct drive *d;
	FILE *f;

	if (! lib.state_dir ||
		(size_t) snprintf(path, sizeof(path), "%s/%s", lib.state_dir, DECISIONS_FILE) >= sizeof(path))
		return;
	f = fopen(path, "re");
	if (! f)
		return;
	while (fgets(line, sizeof(line), f)) {
		if (sscanf(line, "{\"drive\":\"%32[^\"]\",\"used\":%7[a-z]}", name, value) == 2 &&
			strlen(name) < sizeof(d->serial)) {
			d = drive_record(name, true);
			if (d) {
				d->decided = true;
				d->wanted = ! strcmp(value, "true");
			}
		} else if (sscanf(line, "{\"tape\":\"%32[^\"]\",\"excluded\":%7[a-z]}", name, value) == 2 &&
				   ! strcmp(value, "true")) {
			tape_out_add(name);
		}
	}
	fclose(f);
}

/* A drive that this mount uses from the start. One that cannot be opened stays out, and
 * the mount goes on without it. */
static void open_drive(struct drive *d)
{
	int ret;

	if (d->used)
		return;
	ret = drive_open(d);
	d->last_job = JOB_USE;
	d->last_result = -ret;
	get_current_timespec(&d->last_finished);
	if (ret == 0) {
		d->used = true;
		drive_observe(d, 0);
	}
}

/*
 * The drives this mount uses from the start: those a request put into use in an earlier
 * life of the mount, and those of -o drives=<serial>[:<serial>...] that no request took
 * out of use.
 */
static int open_drives(const char *list)
{
	char *copy, *save = NULL, *tok;
	struct changer_drive drive;
	struct drive *d;

	for (d = lib.drives; d; d = d->next) {
		if (! d->decided || ! d->wanted)
			continue;
		if (changer_find_drive(lib.ch, d->serial, &drive) < 0)
			ltfsmsg(AFS0176W, d->serial);
		else
			open_drive(d);
	}

	if (! list || ! list[0])
		return 0;
	copy = strdup(list);
	if (! copy) {
		ltfsmsg(ALC0002E, "drives");
		return -LTFS_NO_MEMORY;
	}
	for (tok = strtok_r(copy, ":", &save); tok; tok = strtok_r(NULL, ":", &save)) {
		if (changer_find_drive(lib.ch, tok, &drive) < 0) {
			ltfsmsg(AFS0176W, tok);
			continue;
		}
		d = drive_record(tok, true);
		if (! d) {
			free(copy);
			ltfsmsg(ALC0002E, "drives");
			return -LTFS_NO_MEMORY;
		}
		if (d->decided && ! d->wanted)
			ltfsmsg(AFS0192I, tok);
		else
			open_drive(d);
	}
	free(copy);
	return 0;
}

/*
 * What is known of a library is kept by its serial number, in two directories: state for
 * what cannot be found out again (a read error of a cartridge, an error of a drive, what
 * requests decided), and cache next to it for what can.
 */
static int state_dir_make(const char *serial)
{
	const char *base = lib.priv->tapelib_data_dir && lib.priv->tapelib_data_dir[0]
		? lib.priv->tapelib_data_dir : TAPELIB_DEFAULT_DATA_DIR;
	char name[64];
	size_t i;

	snprintf(name, sizeof(name), "%s", serial[0] ? serial : "unknown");
	for (i = 0; name[i]; i++)
		if (name[i] == '/' || name[i] == ' ')
			name[i] = '_';
	if (asprintf(&lib.state_dir, "%s/%s/state", base, name) < 0) {
		lib.state_dir = NULL;
		ltfsmsg(ALC0002E, "tapelib_data_dir");
		return -LTFS_NO_MEMORY;
	}
	errno = 0;
	if (mkdir_p(lib.state_dir, S_IRWXU | S_IRGRP | S_IXGRP) != 0 || access(lib.state_dir, W_OK | X_OK) < 0) {
		ltfsmsg(AFS0191E, lib.state_dir, errno);
		return -1;
	}

	/*
	 * The volumes of a library are mounted again and again: the copies of their indexes
	 * go to the cache directory unless an option names another place, or asks for the
	 * capture of the indexes, which does not go with the cache. The mount runs without
	 * the cache when the directory cannot be made.
	 */
	if (lib.priv->index_cache_dir || lib.priv->capture_dir)
		return 0;
	if (asprintf(&lib.cache_dir, "%s/%s/cache", base, name) < 0) {
		lib.cache_dir = NULL;
		return 0;
	}
	errno = 0;
	if (mkdir_p(lib.cache_dir, S_IRWXU | S_IRGRP | S_IXGRP) != 0 || access(lib.cache_dir, W_OK | X_OK) < 0) {
		ltfsmsg(AFS0213W, lib.cache_dir, errno);
		free(lib.cache_dir);
		lib.cache_dir = NULL;
		return 0;
	}
	lib.priv->index_cache_dir = lib.cache_dir;
	ltfsmsg(AFS0212I, lib.cache_dir);
	return 0;
}

static void close_drives(void)
{
	struct drive *d;

	while ((d = lib.drives)) {
		lib.drives = d->next;
		drive_close(d);
		free(d->devname);
		free(d->points);
		free(d);
	}
	while (lib.tapes_out) {
		struct tape_out *o = lib.tapes_out;

		lib.tapes_out = o->next;
		free(o);
	}
}

static int add_arg(struct fuse_args *args, const char *arg)
{
	int ret = fuse_opt_add_arg(args, arg);

	if (ret < 0)
		ltfsmsg(AFS0002E, arg, ret);
	return ret;
}

/* Does the tape backend know the name as one of its drives? */
static bool is_tape_drive(const char *devname, struct ltfs_fuse_data *priv)
{
	struct tape_ops *ops = priv->tape_plugin.ops;
	struct tc_drive_info *list;
	bool found = false;
	int count, i;

	count = ops && ops->get_device_list ? ops->get_device_list(NULL, 0) : 0;
	if (count <= 0)
		return false;
	list = calloc(count, sizeof(*list));
	if (! list)
		return false;
	count = ops->get_device_list(list, count);
	for (i = 0; i < count && ! found; i++)
		found = ! strcmp(list[i].name, devname) || ! strcmp(list[i].serial_number, devname);
	free(list);
	return found;
}

/**
 * Is the device of -o devname a medium changer? The medium changer backend is asked to open
 * it: a backend opens nothing but a changer.
 * @param priv options of the command
 * @return 1 for a medium changer, 0 for anything else, a negative value for an error that
 *         was reported
 */
int library_probe(struct ltfs_fuse_data *priv)
{
	const char *backend = priv->changer_backend_name;
	struct libltfs_plugin plugin;
	struct changer_ops *ops;
	void *handle = NULL;
	int ret;

	if (! backend)
		backend = config_file_get_default_plugin("changer", priv->config);
	if (! backend || ! strcmp(backend, "none"))
		return 0;

	memset(&plugin, 0, sizeof(plugin));
	ret = plugin_load(&plugin, "changer", backend, priv->config);
	if (ret < 0) {
		/* A backend that was asked for by name has to be there */
		if (! priv->changer_backend_name)
			return 0;
		ltfsmsg(AFS0164E, backend, ret);
		return -1;
	}
	/*
	 * Only asked whether it is there: every mount of a single drive comes through here, and
	 * an open would take the device exclusively and log what it found.
	 */
	ops = plugin.ops;
	if (ops->is_connected)
		ret = ops->is_connected(priv->devname);
	else {
		ret = ops->open(priv->devname, &handle);
		if (ret == 0)
			ops->close(handle);
	}
	plugin_unload(&plugin);
	if (ret < 0)
		return 0;

	/* A serial number can be the one of a drive and of a changer */
	if (is_tape_drive(priv->devname, priv)) {
		ltfsmsg(AFS0165E, priv->devname);
		return -1;
	}
	return 1;
}

/**
 * Mount a tape library.
 * @param args FUSE arguments, with the options of altfs already taken out
 * @param priv options of the command
 * @return exit code of the command
 */
int library_main(struct fuse_args *args, struct ltfs_fuse_data *priv)
{
	const char *backend = priv->changer_backend_name;
	struct libltfs_plugin plugin;
	struct changer_ops *ops;
	struct changer_inventory inv;
	struct changer_opts copts;
	void *layer_messages = NULL;
	char *fsname = NULL;
	int ret, rc = 1;

	/* library_probe() found the backend and the changer a moment ago */
	if (! backend)
		backend = config_file_get_default_plugin("changer", priv->config);

	memset(&plugin, 0, sizeof(plugin));
	ret = plugin_load(&plugin, "changer", backend, priv->config);
	if (ret < 0) {
		ltfsmsg(AFS0164E, backend, ret);
		return 1;
	}
	ops = plugin.ops;

	ret = changer_load_messages(&layer_messages);
	if (ret < 0) {
		ltfsmsg(AFS0166E, priv->devname, ret);
		goto out_plugin;
	}

	memset(&copts, 0, sizeof(copts));
	ret = changer_open(&lib.ch, priv->devname, ops, &copts);
	if (ret < 0) {
		ltfsmsg(AFS0166E, priv->devname, ret);
		goto out_messages;
	}

	/* The backend takes its own options out of the arguments */
	ret = ops->parse_opts(changer_backend_handle(lib.ch), args);
	if (ret < 0) {
		ltfsmsg(AFS0169E, ret);
		goto out_close;
	}

	if (changer_inventory(lib.ch, &inv) < 0) {
		ltfsmsg(AFS0166E, priv->devname, -LTFS_NO_MEMORY);
		goto out_close;
	}
	ltfsmsg(AFS0167I, inv.info.vendor, inv.info.model, inv.info.serial_number, inv.n_drives, inv.n_tapes);
	lib.priv = priv;
	if (state_dir_make(inv.info.serial_number) < 0) {
		changer_inventory_free(&inv);
		goto out_close;
	}
	ret = asprintf(&fsname, "-ofsname=altfs-library:%s", inv.info.serial_number);
	changer_inventory_free(&inv);
	if (ret < 0) {
		fsname = NULL;
		ltfsmsg(ALC0002E, "fsname");
		goto out_close;
	}

	lib.owner = getuid();
	lib.group = getgid();
	lib.tape_ops = priv->tape_plugin.ops;
	lib.priv = priv;
	if (copy_args(args, &lib.tape_args) < 0 || copy_args(args, &lib.vol_args) < 0) {
		ltfsmsg(ALC0002E, "arguments");
		goto out_close;
	}
	/* A volume is mounted with the options of this command, on a directory under this
	 * mount point */
	if (fuse_parse_cmdline(&lib.vol_args, &lib.mountpoint, NULL, NULL) < 0 || ! lib.mountpoint) {
		ltfsmsg(AFS0079E, -1);
		goto out_close;
	}
	/* Each drive reads the options of the tape backend from the copy when it is opened.
	 * Here they only leave the arguments, for FUSE knows none of them. */
	ret = ltfs_parse_library_backend_opts(args, lib.tape_ops);
	if (ret < 0) {
		ltfsmsg(AFS0012E);
		goto out_close;
	}
	decisions_load();
	if (open_drives(priv->drives) < 0)
		goto out_close;
	records_sweep();

	/* Every lookup asks this process: what is in the library changes under the kernel */
	if (add_arg(args, fsname) < 0 ||
		add_arg(args, "-oentry_timeout=0") < 0 ||
		add_arg(args, "-oattr_timeout=0") < 0 ||
		add_arg(args, "-onegative_timeout=0") < 0)
		goto out_close;

	rc = fuse_main(args->argc, args->argv, &library_ops, NULL);

out_close:
	close_drives();
	fuse_opt_free_args(&lib.tape_args);
	fuse_opt_free_args(&lib.vol_args);
	free(lib.mountpoint);
	lib.mountpoint = NULL;
	free(fsname);
	free(lib.state_dir);
	lib.state_dir = NULL;
	if (lib.cache_dir) {
		priv->index_cache_dir = NULL;
		free(lib.cache_dir);
		lib.cache_dir = NULL;
	}
	changer_close(lib.ch);
	lib.ch = NULL;
out_messages:
	changer_unload_messages(layer_messages);
out_plugin:
	plugin_unload(&plugin);
	return rc;
}

#endif /* __linux__ */
