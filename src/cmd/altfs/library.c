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
** DESCRIPTION:     Library mount (altfs -o changer=<name>): the file system of a tape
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
**                  A read returns text made from the tables of the changer layer: "key=value"
**                  lines for one object, one line per object for a list. A read never sends
**                  a command to the changer, and nothing but an explicit operation moves a
**                  cartridge.
**
**                  An operation is a rename. The call checks the request and returns; the
**                  work is done by a thread of its own, and how it ended is read from the
**                  object:
**
**                    mv excluded/drives/<serial> drives/     use the drive: open and reserve it
**                    mv drives/<serial> excluded/drives/     stop using it: release and close it
**                    mv tapes/<BARCODE> drives/<serial>/     move the cartridge into the drive
**                    mv drives/<serial>/<BARCODE> tapes/     move it back to storage
**
**                  The volumes of the mounted tapes come on top.
**
*************************************************************************************
*/

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <time.h>
#include <unistd.h>
#include <pthread.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <limits.h>

#include "ltfs_fuse.h"
#include "libltfs/ltfs.h"
#include "libltfs/tape.h"
#include "libltfs/plugin.h"
#include "libltfs/config_file.h"
#include "libaltfschanger/changer.h"

/* Seconds between two looks at the changer for a unit attention it holds for us */
#define ATTENTION_INTERVAL 10

#define UNLABELED "unlabeled"
#define LIST      "list"
#define STATUS    "status"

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
	/* files */
	NODE_TAPES_LIST,        /* tapes/list */
	NODE_TAPE,              /* tapes/<BARCODE> */
	NODE_DRIVES_LIST,       /* drives/list */
	NODE_DRIVE_STATUS,      /* drives/<serial>/status */
	NODE_DRIVE_TAPE,        /* drives/<serial>/<BARCODE> */
	NODE_IE_TAPE,           /* ie-slot/<BARCODE> */
	NODE_EXCLUDED_TAPES_LIST,   /* excluded/tapes/list */
	NODE_EXCLUDED_TAPE,         /* excluded/tapes/unlabeled<n> */
	NODE_EXCLUDED_DRIVES_LIST,  /* excluded/drives/list */
	NODE_EXCLUDED_DRIVE,        /* excluded/drives/<serial> */
};

#define IS_DIR(node) ((node) >= NODE_ROOT && (node) <= NODE_EXCLUDED_DRIVES)

/* A path taken apart: up to three components */
struct where {
	enum node node;
	char drive[TAPE_SERIAL_LEN_MAX + 1];    /* <serial> of the path, if it has one */
	char tape[CHANGER_VOLTAG_MAX + 16];     /* <BARCODE> or unlabeled<n> of the path, if it has one */
};

/* The operations on a drive */
enum job {
	JOB_NONE,
	JOB_USE,        /* open and reserve the drive */
	JOB_EXCLUDE,    /* release and close it */
	JOB_MOVE,       /* move a cartridge into the drive and load it */
	JOB_RETURN,     /* unload the cartridge and move it back to storage */
};

static const char *job_name(enum job job)
{
	switch (job) {
		case JOB_USE:     return "use";
		case JOB_EXCLUDE: return "exclude";
		case JOB_MOVE:    return "move";
		case JOB_RETURN:  return "return";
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
	enum job last_job;        /* the operation that ended last */
	char last_tape[CHANGER_VOLTAG_MAX + 1]; /* the cartridge of last_job */
	int last_result;          /* 0, or the LTFS error code of last_job */
	struct ltfs_timespec last_finished;
	char *devname;            /* what the tape backend opened */
	struct ltfs_volume *vol;  /* holds the open device */
};


static struct {
	struct changer *ch;
	uid_t owner;
	gid_t group;
	struct tape_ops *tape_ops;
	struct fuse_args tape_args;   /* the options as given, for the tape backend of each drive */
	struct drive *drives;         /* under lock */
	unsigned jobs;                /* operations that run now, under lock */
	pthread_cond_t job_cond;      /* an operation ended */

	pthread_t attention_thread;
	bool attention_running;
	bool stop;
	pthread_mutex_t lock;
	pthread_cond_t cond;
} lib = {
	.lock = PTHREAD_MUTEX_INITIALIZER,
	.cond = PTHREAD_COND_INITIALIZER,
	.job_cond = PTHREAD_COND_INITIALIZER,
};

/* The text of one read, made when the file is opened */
struct text {
	char *buf;
	size_t len, size;
	bool failed;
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

static void text_add_time(struct text *t, const char *key, const struct ltfs_timespec *ts)
{
	char when[32] = "";
	struct tm tm;

	if (ts->tv_sec && ltfs_gmtime(&ts->tv_sec, &tm))
		strftime(when, sizeof(when), "%Y-%m-%dT%H:%M:%SZ", &tm);
	text_add(t, "%s=%s\n", key, when);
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
static int tape_move(struct drive *d)
{
	int ret;

	ret = changer_load(lib.ch, d->job_tape, d->serial);
	if (ret < 0)
		ltfsmsg(AFS0179W, d->job_tape, d->serial, ret);
	else
		ltfsmsg(AFS0178I, d->job_tape, d->serial);
	return ret;
}

/* Unload the cartridge and move it to where it came from, or to a free slot */
static int tape_return(struct drive *d)
{
	int ret;

	ret = ltfs_release_medium(d->vol);
	if (ret == 0)
		ret = changer_return(lib.ch, d->serial);
	if (ret < 0)
		ltfsmsg(AFS0181W, d->job_tape, d->serial, ret);
	else
		ltfsmsg(AFS0180I, d->job_tape, d->serial);
	return ret;
}

static void job_done(struct drive *d, int ret)
{
	pthread_mutex_lock(&lib.lock);
	if (ret == 0 && (d->job == JOB_USE || d->job == JOB_EXCLUDE))
		d->used = d->job == JOB_USE;
	strcpy(d->last_tape, d->job_tape);
	d->job_tape[0] = '\0';
	d->last_job = d->job;
	d->last_result = ret < 0 ? -ret : ret;
	get_current_timespec(&d->last_finished);
	d->job = JOB_NONE;
	lib.jobs--;
	pthread_cond_broadcast(&lib.job_cond);
	pthread_mutex_unlock(&lib.lock);
}

static void *job_main(void *arg)
{
	struct drive *d = arg;

	int ret;

	switch (d->job) {
		case JOB_USE:     ret = drive_open(d); break;
		case JOB_EXCLUDE: ret = drive_close(d); break;
		case JOB_MOVE:    ret = tape_move(d); break;
		case JOB_RETURN:  ret = tape_return(d); break;
		default:          ret = -LTFS_UNSUPPORTED; break;
	}
	job_done(d, ret);
	return NULL;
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
	struct drive *d, *other;
	int ret = 0;

	pthread_mutex_lock(&lib.lock);
	d = drive_record(serial, true);
	if (! d)
		ret = -ENOMEM;
	else if (lib.stop)
		ret = -ESHUTDOWN;
	else if (d->job)
		ret = -EBUSY;
	else if (d->used == (job == JOB_USE))
		ret = -ENOENT;
	/* One operation at a time on a cartridge, too */
	for (other = lib.drives; tape && other && ret == 0; other = other->next)
		if (other->job && ! strcmp(other->job_tape, tape))
			ret = -EBUSY;
	if (ret == 0) {
		snprintf(d->job_tape, sizeof(d->job_tape), "%s", tape ? tape : "");
		pthread_attr_init(&attr);
		pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
		d->job = job;
		lib.jobs++;
		ret = pthread_create(&thread, &attr, job_main, d);
		pthread_attr_destroy(&attr);
		if (ret) {
			ltfsmsg(AFS0177E, job_name(job), serial, ret);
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
	int n = 0;

	memset(w, 0, sizeof(*w));
	w->node = NODE_NONE;
	if (strlen(path) >= sizeof(buf))
		return;
	strcpy(buf, path);
	for (tok = strtok_r(buf, "/", &save); tok; tok = strtok_r(NULL, "/", &save)) {
		if (n == 4)
			return;
		c[n++] = tok;
	}

	if (n == 0) {
		w->node = NODE_ROOT;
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
			return false;
		case NODE_TAPE:
			if (unlabeled_number(w->tape) >= 0)
				return false;
			/* A barcode that two cartridges carry is still one name here */
			ret = changer_find_tape(lib.ch, w->tape, &tape);
			return ret == 0 || ret == -LTFS_BARCODE_AMBIGUOUS;
		case NODE_DRIVE_DIR:
		case NODE_DRIVE_STATUS:
			return drive_is_used(w->drive) && changer_find_drive(lib.ch, w->drive, &drive) == 0;
		case NODE_DRIVE_TAPE:
			return drive_is_used(w->drive) && changer_find_drive(lib.ch, w->drive, &drive) == 0 &&
				drive.full && drive.barcode[0] && ! strcmp(drive.barcode, w->tape);
		case NODE_IE_TAPE:
			return tape_is_at(w->tape, CHANGER_ELEMENT_IMPORT_EXPORT, 0);
		case NODE_EXCLUDED_TAPE:
			n = unlabeled_number(w->tape);
			if (n < 0 || changer_inventory(lib.ch, &inv) < 0)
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

static void text_drive(struct text *t, const struct changer_drive *d)
{
	char devname[PATH_MAX];
	struct drive rec;

	drive_snapshot(d->serial, &rec, devname, sizeof(devname));
	text_add(t, "serial=%s\n", d->serial);
	text_add(t, "address=%u\n", d->address);
	text_add(t, "used=%s\n", rec.used ? "yes" : "no");
	text_add(t, "device=%s\n", devname);
	/* The operation that runs now, and how the one before ended (an LTFS error code, 0 is success) */
	text_add(t, "job=%s\n", job_name(rec.job));
	text_add(t, "job_tape=%s\n", rec.job_tape);
	text_add(t, "last_job=%s\n", job_name(rec.last_job));
	text_add(t, "last_tape=%s\n", rec.last_tape);
	if (rec.last_job)
		text_add(t, "last_result=%d\n", rec.last_result);
	else
		text_add(t, "last_result=\n");
	text_add_time(t, "last_finished", &rec.last_finished);
	text_add(t, "tape=%s\n", ! d->full ? "" : d->barcode[0] ? d->barcode : UNLABELED);
	text_add(t, "accessible=%s\n", d->accessible ? "yes" : "no");
	if (d->exception)
		text_add(t, "exception=%02X/%02X\n", d->asc, d->ascq);
	else
		text_add(t, "exception=\n");
}

/* The operation that runs on the cartridge now, and the last one that ended, with its drive */
static void text_tape_job(struct text *t, const char *barcode)
{
	struct drive *d, *last = NULL;
	const char *job = "", *job_drive = "";

	pthread_mutex_lock(&lib.lock);
	for (d = lib.drives; d && barcode[0]; d = d->next) {
		if (d->job && ! strcmp(d->job_tape, barcode)) {
			job = job_name(d->job);
			job_drive = d->serial;
		}
		if (d->last_job && ! strcmp(d->last_tape, barcode) &&
			(! last || d->last_finished.tv_sec > last->last_finished.tv_sec ||
			 (d->last_finished.tv_sec == last->last_finished.tv_sec &&
			  d->last_finished.tv_nsec > last->last_finished.tv_nsec)))
			last = d;
	}
	text_add(t, "job=%s\n", job);
	text_add(t, "job_drive=%s\n", job_drive);
	text_add(t, "last_job=%s\n", last ? job_name(last->last_job) : "");
	text_add(t, "last_drive=%s\n", last ? last->serial : "");
	if (last)
		text_add(t, "last_result=%d\n", last->last_result);
	else
		text_add(t, "last_result=\n");
	pthread_mutex_unlock(&lib.lock);
}

static void text_tape(struct text *t, const struct changer_tape *tape, const struct changer_inventory *inv)
{
	text_add(t, "barcode=%s\n", tape->barcode);
	if (! tape->barcode[0])
		text_add(t, "raw_volume_tag=%s\n", tape->raw_voltag);
	text_add(t, "where=%s\n", where_name(tape->where));
	text_add(t, "address=%u\n", tape->address);
	text_add(t, "drive=%s\n", drive_of(tape, inv));
	text_add(t, "state=%s\n", changer_tape_state_name(tape->state));
	text_tape_job(t, tape->barcode);
	if (tape->home)
		text_add(t, "home=%u\n", tape->home);
	else
		text_add(t, "home=\n");
	if (tape->state == CHANGER_TAPE_NOT_ACCESSIBLE)
		text_add(t, "exception=%02X/%02X\n", tape->asc, tape->ascq);
	else
		text_add(t, "exception=\n");
	text_add_time(t, "first_seen", &tape->first_seen);
	text_add_time(t, "last_seen", &tape->last_seen);
}

/* One line of a list of cartridges */
static void line_tape(struct text *t, const char *name, const struct changer_tape *tape,
					  const struct changer_inventory *inv)
{
	const char *drive = drive_of(tape, inv);

	text_add(t, "%s where=%s address=%u drive=%s state=%s\n", name, where_name(tape->where), tape->address,
			 drive[0] ? drive : "-", changer_tape_state_name(tape->state));
}

/* One line of a list of drives */
static void line_drive(struct text *t, const struct changer_drive *d)
{
	text_add(t, "%s address=%u tape=%s accessible=%s\n", d->serial, d->address,
			 ! d->full ? "-" : d->barcode[0] ? d->barcode : UNLABELED, d->accessible ? "yes" : "no");
}

/*
 * Make the text of a file from one snapshot of the tables.
 * @return 0, -ENOENT when the object is gone, or another negative errno
 */
static int make_text(const struct where *w, struct text *t)
{
	struct changer_inventory inv;
	size_t i, first_unlabeled;
	char name[32];
	bool found = false;
	long n;

	if (changer_inventory(lib.ch, &inv) < 0)
		return -EIO;
	first_unlabeled = inv.n_tapes - inv.n_unlabeled;

	switch (w->node) {
		case NODE_TAPES_LIST:
			for (i = 0; i < first_unlabeled; i++)
				line_tape(t, inv.tapes[i].barcode, &inv.tapes[i], &inv);
			found = true;
			break;
		case NODE_EXCLUDED_TAPES_LIST:
			for (i = 0; i < inv.n_unlabeled; i++) {
				snprintf(name, sizeof(name), UNLABELED "%zu", i);
				line_tape(t, name, &inv.tapes[first_unlabeled + i], &inv);
			}
			found = true;
			break;
		case NODE_DRIVES_LIST:
		case NODE_EXCLUDED_DRIVES_LIST:
			/* A drive the changer cannot name (no DVCID) is in no list */
			for (i = 0; i < inv.n_drives; i++)
				if (inv.drives[i].serial[0] &&
					drive_is_used(inv.drives[i].serial) == (w->node == NODE_DRIVES_LIST))
					line_drive(t, &inv.drives[i]);
			found = true;
			break;
		case NODE_DRIVE_STATUS:
		case NODE_EXCLUDED_DRIVE:
			for (i = 0; i < inv.n_drives && ! found; i++) {
				if (inv.drives[i].serial[0] && ! strcmp(inv.drives[i].serial, w->drive)) {
					text_drive(t, &inv.drives[i]);
					found = true;
				}
			}
			break;
		case NODE_EXCLUDED_TAPE:
			n = unlabeled_number(w->tape);
			if (n >= 0 && (size_t) n < inv.n_unlabeled) {
				/* The number is the rank by element address at this moment */
				text_add(t, "number_is_stable=no\n");
				text_tape(t, &inv.tapes[first_unlabeled + n], &inv);
				found = true;
			}
			break;
		case NODE_TAPE:
		case NODE_DRIVE_TAPE:
		case NODE_IE_TAPE:
			/* The same text under every name of the cartridge. Two cartridges with one
			 * barcode are two blocks, apart by an empty line. */
			for (i = 0; i < first_unlabeled; i++) {
				if (! strcmp(inv.tapes[i].barcode, w->tape)) {
					if (found)
						text_add(t, "\n");
					text_tape(t, &inv.tapes[i], &inv);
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
			(w.node == NODE_TAPE || w.node == NODE_DRIVE_TAPE || w.node == NODE_IE_TAPE ? 0600 : 0400);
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
	(void) offset;
	(void) fi;

	resolve(path, &w);
	if (! node_exists(&w))
		return -ENOENT;
	if (! IS_DIR(w.node))
		return -ENOTDIR;

	filler(buf, ".", NULL, 0);
	filler(buf, "..", NULL, 0);

	if (w.node == NODE_ROOT) {
		filler(buf, "tapes", NULL, 0);
		filler(buf, "drives", NULL, 0);
		filler(buf, "ie-slot", NULL, 0);
		filler(buf, "excluded", NULL, 0);
		return 0;
	}
	if (w.node == NODE_EXCLUDED) {
		filler(buf, "tapes", NULL, 0);
		filler(buf, "drives", NULL, 0);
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
				/* Sorted by barcode: the cartridges that share one are neighbors */
				if (strcmp(inv.tapes[i].barcode, last))
					filler(buf, inv.tapes[i].barcode, NULL, 0);
				last = inv.tapes[i].barcode;
			}
			break;
		case NODE_EXCLUDED_TAPES:
			filler(buf, LIST, NULL, 0);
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
	if (IS_DIR(w.node))
		return -EISDIR;
	if (! caller_is_admin())
		return -EACCES;
	/* No operation is taken yet */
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

/* The checks of a move into a drive, on the tables as they are now */
static int rename_move(const char *barcode, const char *serial)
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
	if (tape.where == CHANGER_ELEMENT_DATA_TRANSFER)
		/* In this drive already, or in another one: it goes back to storage first */
		return tape.address == drive.address ? -EEXIST : -EBUSY;
	if (tape.state == CHANGER_TAPE_MOVING || drive.full)
		return -EBUSY;
	/* From storage only: what is in the import/export station is imported first */
	if (tape.where != CHANGER_ELEMENT_STORAGE || tape.state != CHANGER_TAPE_AVAILABLE)
		return -EPERM;
	return job_start(serial, JOB_MOVE, barcode);
}

/*
 * An operation. The names say what is asked for; nothing is renamed. The call returns
 * when the request is accepted, and the object moves when the operation has ended well.
 */
static int library_rename(const char *from, const char *to)
{
	struct where f, t;

	resolve(from, &f);
	resolve(to, &t);
	if (! node_exists(&f))
		return -ENOENT;
	if (! caller_is_admin())
		return -EACCES;

	if (f.node == NODE_EXCLUDED_DRIVE && t.node == NODE_DRIVE_DIR)
		return strcmp(f.drive, t.drive) ? -EINVAL : job_start(f.drive, JOB_USE, NULL);
	if (f.node == NODE_DRIVE_DIR && t.node == NODE_EXCLUDED_DRIVE)
		return strcmp(f.drive, t.drive) ? -EINVAL : job_start(f.drive, JOB_EXCLUDE, NULL);
	if (f.node == NODE_TAPE && t.node == NODE_DRIVE_TAPE)
		return strcmp(f.tape, t.tape) ? -EPERM : rename_move(f.tape, t.drive);
	if (f.node == NODE_DRIVE_TAPE && t.node == NODE_TAPE)
		/* The source exists: the drive is used and holds this cartridge */
		return strcmp(f.tape, t.tape) ? -EINVAL : job_start(f.drive, JOB_RETURN, f.tape);
	return -EPERM;
}

static int library_read(const char *path, char *buf, size_t size, off_t offset, struct fuse_file_info *fi)
{
	struct text *t = (struct text *) (uintptr_t) fi->fh;
	(void) path;

	if (! t || offset < 0 || (size_t) offset >= t->len)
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

static int library_statfs(const char *path, struct statvfs *st)
{
	(void) path;

	/* The root holds no data. The volumes answer for themselves. */
	memset(st, 0, sizeof(*st));
	st->f_bsize = st->f_frsize = 4096;
	st->f_namemax = 255;
	return 0;
}

/*
 * A changer keeps a unit attention until somebody sends it a command: a door that was
 * opened, an inventory that changed. Ask now and then, so that the tables follow what the
 * operator did at the panel. This sends TEST UNIT READY and, after a change, READ ELEMENT
 * STATUS. It never moves a cartridge.
 */
static void *attention_main(void *arg)
{
	struct timespec until;
	(void) arg;

	pthread_mutex_lock(&lib.lock);
	while (! lib.stop) {
		clock_gettime(CLOCK_REALTIME, &until);
		until.tv_sec += ATTENTION_INTERVAL;
		pthread_cond_timedwait(&lib.cond, &lib.lock, &until);
		if (lib.stop)
			break;
		pthread_mutex_unlock(&lib.lock);
		changer_check_attention(lib.ch);
		pthread_mutex_lock(&lib.lock);
	}
	pthread_mutex_unlock(&lib.lock);
	return NULL;
}

/* Threads start here, not before: fuse_main() forks to go to the background */
static void *library_init(struct fuse_conn_info *conn)
{
	int ret;
	(void) conn;

	ret = pthread_create(&lib.attention_thread, NULL, attention_main, NULL);
	if (ret)
		ltfsmsg(AFS0170W, ret);
	else
		lib.attention_running = true;
	return NULL;
}

static void library_destroy(void *data)
{
	(void) data;

	/* No new operation from here, and those that run are waited for */
	pthread_mutex_lock(&lib.lock);
	lib.stop = true;
	pthread_cond_signal(&lib.cond);
	while (lib.jobs)
		pthread_cond_wait(&lib.job_cond, &lib.lock);
	pthread_mutex_unlock(&lib.lock);

	if (lib.attention_running) {
		pthread_join(lib.attention_thread, NULL);
		lib.attention_running = false;
	}
}

static struct fuse_operations library_ops = {
	.init    = library_init,
	.destroy = library_destroy,
	.getattr = library_getattr,
	.readdir = library_readdir,
	.open    = library_open,
	.rename  = library_rename,
	.read    = library_read,
	.release = library_release,
	.statfs  = library_statfs,
	/* A rename that is an operation replaces the name of a cartridge. A file that is open
	 * then (altfs mounts with hard_remove) is still read and released: by its handle. */
	.flag_nullpath_ok = 1,
};

/*
 * -o drives=<serial>[:<serial>...]: the drives this mount uses from the start. A drive
 * that cannot be opened stays excluded, and the mount goes on without it.
 */
static int open_drives(const char *list)
{
	char *copy, *save = NULL, *tok;
	struct changer_drive drive;
	struct drive *d;
	int ret;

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
		if (d->used)
			continue;
		ret = drive_open(d);
		d->last_job = JOB_USE;
		d->last_result = -ret;
		get_current_timespec(&d->last_finished);
		if (ret == 0)
			d->used = true;
	}
	free(copy);
	return 0;
}

static void close_drives(void)
{
	struct drive *d;

	while ((d = lib.drives)) {
		lib.drives = d->next;
		drive_close(d);
		free(d->devname);
		free(d);
	}
}

static int add_arg(struct fuse_args *args, const char *arg)
{
	int ret = fuse_opt_add_arg(args, arg);

	if (ret < 0)
		ltfsmsg(AFS0002E, arg, ret);
	return ret;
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

	if (! backend)
		backend = config_file_get_default_plugin("changer", priv->config);
	if (! backend || ! strcmp(backend, "none")) {
		ltfsmsg(AFS0165E);
		return 1;
	}

	memset(&plugin, 0, sizeof(plugin));
	ret = plugin_load(&plugin, "changer", backend, priv->config);
	if (ret < 0) {
		ltfsmsg(AFS0164E, backend, ret);
		return 1;
	}
	ops = plugin.ops;

	ret = changer_load_messages(&layer_messages);
	if (ret < 0) {
		ltfsmsg(AFS0166E, priv->changer, ret);
		goto out_plugin;
	}

	memset(&copts, 0, sizeof(copts));
	ret = changer_open(&lib.ch, priv->changer, ops, &copts);
	if (ret < 0) {
		ltfsmsg(AFS0166E, priv->changer, ret);
		goto out_messages;
	}

	/* The backend takes its own options out of the arguments */
	ret = ops->parse_opts(changer_backend_handle(lib.ch), args);
	if (ret < 0) {
		ltfsmsg(AFS0169E, ret);
		goto out_close;
	}

	if (changer_inventory(lib.ch, &inv) < 0) {
		ltfsmsg(AFS0166E, priv->changer, -LTFS_NO_MEMORY);
		goto out_close;
	}
	ltfsmsg(AFS0167I, inv.info.vendor, inv.info.model, inv.info.serial_number, inv.n_drives, inv.n_tapes);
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
	if (copy_args(args, &lib.tape_args) < 0) {
		ltfsmsg(ALC0002E, "arguments");
		goto out_close;
	}
	/* Each drive reads the options of the tape backend from the copy when it is opened.
	 * Here they only leave the arguments, for FUSE knows none of them. */
	ret = ltfs_parse_library_backend_opts(args, lib.tape_ops);
	if (ret < 0) {
		ltfsmsg(AFS0012E);
		goto out_close;
	}
	if (open_drives(priv->drives) < 0)
		goto out_close;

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
	free(fsname);
	changer_close(lib.ch);
	lib.ch = NULL;
out_messages:
	changer_unload_messages(layer_messages);
out_plugin:
	plugin_unload(&plugin);
	return rc;
}
