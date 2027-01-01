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
** FILE NAME:       tapelib_fsops.c
**
** DESCRIPTION:     The tree of a tape library as file system operations: the table
**                  tapelib_fsops. A read gives a text, and a rename is an action.
**
*************************************************************************************
*/

#include "libaltfschanger/tapelib_internal.h"
#include "libaltfschanger/tapelib_cond.h"
#include "libaltfschanger/tapelib_action.h"
#include "libaltfschanger/tapelib_text.h"

static bool node_exists(const struct where *w);

/* The number of unlabeled<n>, or -1 when the name is not of that form */
long tl_unlabeled_number(const char *name)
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

	ret = changer_find_tape(tl_lib.ch, barcode, &tape);
	if (ret == 0)
		return tape.where == type && (! address || tape.address == address);
	if (ret != -LTFS_BARCODE_AMBIGUOUS || changer_inventory(tl_lib.ch, &inv) < 0)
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
		case NODE_LIBRARY_REFRESH:
			return false;
		case NODE_VOLUME:
		case NODE_VOLUME_INSIDE:
			return tl_volume_of(w->tape, NULL, 0) != VOL_NONE;
		case NODE_TAPE:
			if (tl_unlabeled_number(w->tape) >= 0)
				return false;
			/* A barcode that two cartridges carry is still one name here */
			ret = changer_find_tape(tl_lib.ch, w->tape, &tape);
			return ret == -LTFS_BARCODE_AMBIGUOUS ? ! tl_tape_is_left_out(w->tape)
				: ret == 0 && ! tl_tape_is_excluded(&tape);
		case NODE_DRIVE_DIR:
		case NODE_DRIVE_STATUS:
		case NODE_DRIVE_FORMAT:
		case NODE_DRIVE_UNFORMAT:
		case NODE_DRIVE_CHECK:
		case NODE_DRIVE_ROLLBACK:
		case NODE_DRIVE_POINTS:
			return tl_drive_is_used(w->drive) && changer_find_drive(tl_lib.ch, w->drive, &drive) == 0;
		case NODE_DRIVE_TAPE:
			return tl_drive_is_used(w->drive) && changer_find_drive(tl_lib.ch, w->drive, &drive) == 0 &&
				drive.full && drive.barcode[0] && ! strcmp(drive.barcode, w->tape);
		case NODE_IE_TAPE:
			return tape_is_at(w->tape, CHANGER_ELEMENT_IMPORT_EXPORT, 0);
		case NODE_EXCLUDED_TAPE:
			n = tl_unlabeled_number(w->tape);
			if (n < 0) {
				ret = changer_find_tape(tl_lib.ch, w->tape, &tape);
				return ret == -LTFS_BARCODE_AMBIGUOUS ? tl_tape_is_left_out(w->tape)
					: ret == 0 && tl_tape_is_excluded(&tape);
			}
			if (changer_inventory(tl_lib.ch, &inv) < 0)
				return false;
			found = (size_t) n < inv.n_unlabeled;
			changer_inventory_free(&inv);
			return found;
		case NODE_EXCLUDED_DRIVE:
			return ! tl_drive_is_used(w->drive) && changer_find_drive(tl_lib.ch, w->drive, &drive) == 0;
		default:
			return true;
	}
}

const char *tl_drive_of(const struct changer_tape *tape, const struct changer_inventory *inv)
{
	size_t i;

	if (tape->where == CHANGER_ELEMENT_DATA_TRANSFER)
		for (i = 0; i < inv->n_drives; i++)
			if (inv->drives[i].address == tape->address)
				return inv->drives[i].serial;
	return "";
}

/* Reads are for root and for the user who mounted the library */
static bool caller_is_admin(void)
{
	uid_t uid = tl_lib.host.caller_uid ? tl_lib.host.caller_uid(tl_lib.host.priv) : tl_lib.owner;

	return uid == 0 || uid == tl_lib.owner;
}

/* The attributes of a node that exists. The owner is for the front end: the user who
 * started the library. */
static void node_attr(const struct where *w, struct dentry_attr *attr)
{
	struct ltfs_timespec now;

	get_current_timespec(&now);
	memset(attr, 0, sizeof(*attr));
	attr->create_time = attr->access_time = attr->modify_time = attr->change_time = now;
	if (IS_DIR(w->node)) {
		attr->isdir = true;
		attr->perm = 0755;
		attr->nlink = 2;
	} else {
		/* The size is not known before the file is opened: it is read with direct I/O.
		 * A cartridge is the target of a rename: mv asks before it replaces a file that
		 * its user cannot write, so these carry the write bit. Nothing can be written. */
		attr->perm = IS_REQUEST(w->node) ? 0200
			: w->node == NODE_TAPE || w->node == NODE_DRIVE_TAPE || w->node == NODE_IE_TAPE ||
			  w->node == NODE_EXCLUDED_TAPE ? 0600 : 0400;
		attr->readonly = ! (attr->perm & 0200);
		attr->nlink = 1;
	}
}

static int tree_getattr_path(const char *path, struct dentry_attr *attr, ltfs_file_id *id, void *ctx)
{
	struct where w;
	(void) ctx;

	id->uid = id->ino = 0;
	resolve(path, &w);
	if (! node_exists(&w))
		return -ENOENT;
	/* The directory of a volume that no file system is mounted on yet, or any more */
	if (w.node == NODE_VOLUME_INSIDE)
		return -ENXIO;
	node_attr(&w, attr);
	return 0;
}

static int tree_getattr(void *handle, struct dentry_attr *attr, void *ctx)
{
	struct text *t = handle;
	(void) ctx;

	node_attr(&t->w, attr);
	return 0;
}

/* The names in a directory, without "." and "..": those are of the front end */
static int tree_readdir(void *handle, void *buf, ltfs_dir_filler filler, void *filler_priv, void *ctx)
{
	struct text *t = handle;
	struct changer_inventory inv;
	struct where w = t->w;
	const char *last = "";
	char unlabeled[32];
	size_t i, first_unlabeled;
	struct drive *d;
	(void) ctx;

	if (! t->dir)
		return -ENOTDIR;
	/* The directory may be gone since it was opened */
	if (! node_exists(&w))
		return -ENOENT;

	if (w.node == NODE_ROOT) {
		filler(buf, LIBRARY, filler_priv);
		filler(buf, "tapes", filler_priv);
		filler(buf, "drives", filler_priv);
		filler(buf, "ie-slot", filler_priv);
		filler(buf, "excluded", filler_priv);
		pthread_mutex_lock(&tl_lib.lock);
		for (d = tl_lib.drives; d; d = d->next)
			if (d->volume != VOL_NONE)
				filler(buf, d->vol_tape, filler_priv);
		pthread_mutex_unlock(&tl_lib.lock);
		return 0;
	}
	if (w.node == NODE_EXCLUDED) {
		filler(buf, "tapes", filler_priv);
		filler(buf, "drives", filler_priv);
		return 0;
	}
	if (w.node == NODE_LIBRARY) {
		filler(buf, STATUS, filler_priv);
		return 0;
	}

	if (changer_inventory(tl_lib.ch, &inv) < 0)
		return -EIO;
	first_unlabeled = inv.n_tapes - inv.n_unlabeled;

	switch (w.node) {
		case NODE_TAPES:
		case NODE_IE:
			if (w.node == NODE_TAPES)
				filler(buf, LIST, filler_priv);
			for (i = 0; i < first_unlabeled; i++) {
				if (w.node == NODE_IE && inv.tapes[i].where != CHANGER_ELEMENT_IMPORT_EXPORT)
					continue;
				/* tapes/ has the cartridges that the mount uses */
				if (w.node == NODE_TAPES && tl_tape_is_excluded(&inv.tapes[i]))
					continue;
				/* Sorted by barcode: the cartridges that share one are neighbors */
				if (strcmp(inv.tapes[i].barcode, last))
					filler(buf, inv.tapes[i].barcode, filler_priv);
				last = inv.tapes[i].barcode;
			}
			break;
		case NODE_EXCLUDED_TAPES:
			filler(buf, LIST, filler_priv);
			for (i = 0; i < first_unlabeled; i++) {
				if (tl_tape_is_excluded(&inv.tapes[i]) && strcmp(inv.tapes[i].barcode, last))
					filler(buf, inv.tapes[i].barcode, filler_priv);
				last = inv.tapes[i].barcode;
			}
			for (i = 0; i < inv.n_unlabeled; i++) {
				snprintf(unlabeled, sizeof(unlabeled), UNLABELED "%zu", i);
				filler(buf, unlabeled, filler_priv);
			}
			break;
		case NODE_DRIVES:
		case NODE_EXCLUDED_DRIVES:
			filler(buf, LIST, filler_priv);
			for (i = 0; i < inv.n_drives; i++)
				if (inv.drives[i].serial[0] &&
					tl_drive_is_used(inv.drives[i].serial) == (w.node == NODE_DRIVES))
					filler(buf, inv.drives[i].serial, filler_priv);
			break;
		case NODE_DRIVE_DIR:
			filler(buf, STATUS, filler_priv);
			filler(buf, FORMAT, filler_priv);
			filler(buf, UNFORMAT, filler_priv);
			filler(buf, CHECK, filler_priv);
			filler(buf, ROLLBACK, filler_priv);
			filler(buf, POINTS, filler_priv);
			for (i = 0; i < inv.n_drives; i++)
				if (! strcmp(inv.drives[i].serial, w.drive) && inv.drives[i].full && inv.drives[i].barcode[0])
					filler(buf, inv.drives[i].barcode, filler_priv);
			break;
		default:
			break;
	}

	changer_inventory_free(&inv);
	return 0;
}

/* Open a directory: the handle says which one */
static int tree_opendir(const struct where *w, void **handle)
{
	struct text *t;

	if (! node_exists(w))
		return -ENOENT;
	if (w->node == NODE_VOLUME || w->node == NODE_VOLUME_INSIDE)
		return -ENXIO;
	if (! IS_DIR(w->node))
		return -ENOTDIR;
	t = calloc(1, sizeof(*t));
	if (! t)
		return -ENOMEM;
	t->dir = true;
	t->w = *w;
	*handle = t;
	return 0;
}

/* use_iosched tells a file from a directory, as in the table of a volume: a front end
 * opens a directory without the scheduler */
static int tree_open(const char *path, bool open_write, bool use_iosched, void **handle, void *ctx)
{
	struct where w;
	struct text *t;
	int ret;
	(void) ctx;

	resolve(path, &w);
	if (! use_iosched)
		return tree_opendir(&w, handle);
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
		if (! open_write)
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
		t->w = w;
		*handle = t;
		return 0;
	}
	if (open_write)
		return -EPERM;

	t = calloc(1, sizeof(*t));
	if (! t)
		return -ENOMEM;
	ret = tl_make_text(&w, t);
	if (ret < 0) {
		free(t->buf);
		free(t);
		return ret;
	}

	t->w = w;
	*handle = t;
	return 0;
}

/* A move or a mount of a cartridge with a drive: the checks, on the tables as they are now */
static int rename_into_drive(const char *barcode, const char *serial, enum action action)
{
	struct changer_drive drive;
	struct changer_tape tape;
	int ret;

	if (! tl_drive_is_used(serial) || changer_find_drive(tl_lib.ch, serial, &drive) < 0)
		return -ENOENT;
	ret = changer_find_tape(tl_lib.ch, barcode, &tape);
	if (ret == -LTFS_BARCODE_AMBIGUOUS)
		return -ENOTUNIQ;
	if (ret < 0)
		return -ENOENT;
	ret = tl_check_into_drive(&tape, &drive, action == ACTION_MOUNT, tl_library_can_move_now());
	if (ret < 0)
		return ret;
	return tl_action_start(serial, action, barcode);
}

/* drives/<serial>/<old> to drives/<serial>/<new>: the checks, on the tables as they are now */
static int rename_exchange(const char *old, const char *next, const char *serial)
{
	static pthread_mutex_t request_lock = PTHREAD_MUTEX_INITIALIZER;
	struct changer_tape tape;
	struct drive *d, *other;
	int ret;

	ret = changer_find_tape(tl_lib.ch, next, &tape);
	if (ret == -LTFS_BARCODE_AMBIGUOUS)
		return -ENOTUNIQ;
	if (ret < 0 || tl_tape_is_excluded(&tape))
		return -ENOENT;
	if (tape.where == CHANGER_ELEMENT_DATA_TRANSFER || tape.state == CHANGER_TAPE_MOVING)
		return -EBUSY;
	/* From storage only, as with a move */
	if (tape.where != CHANGER_ELEMENT_STORAGE || tape.state != CHANGER_TAPE_AVAILABLE)
		return -EPERM;
	ret = tl_library_can_move_now();
	if (ret < 0)
		return ret;

	pthread_mutex_lock(&request_lock);
	pthread_mutex_lock(&tl_lib.lock);
	d = tl_drive_record(serial, false);
	ret = ! d ? -ENOENT : d->action ? -EBUSY : 0;
	for (other = tl_lib.drives; other && ret == 0; other = other->next)
		if (tl_drive_action_has(other, next))
			ret = -EBUSY;
	if (ret == 0)
		snprintf(d->action_other, sizeof(d->action_other), "%s", next);
	pthread_mutex_unlock(&tl_lib.lock);
	if (ret == 0) {
		ret = tl_action_start(serial, ACTION_EXCHANGE, old);
		if (ret < 0) {
			pthread_mutex_lock(&tl_lib.lock);
			if (! d->action)
				d->action_other[0] = '\0';
			pthread_mutex_unlock(&tl_lib.lock);
		}
	}
	pthread_mutex_unlock(&request_lock);
	return ret;
}

/*
 * An operation. The names say what is asked for; nothing is renamed. The call returns
 * when the request is accepted, and the object moves when the operation has ended well.
 */
static int tree_rename(const char *from, const char *to, ltfs_file_id *id, void *ctx)
{
	struct where f, t;
	int ret;
	(void) ctx;

	id->uid = id->ino = 0;
	resolve(from, &f);
	resolve(to, &t);
	if (! caller_is_admin())
		return node_exists(&f) ? -EACCES : -ENOENT;
	/* An operation: the names are checked against what the changer says now */
	ret = tl_library_refresh();
	tl_drives_records_read();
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
		return strcmp(f.drive, t.drive) ? -EINVAL : tl_action_start(f.drive, ACTION_USE, NULL);
	if (f.node == NODE_DRIVE_DIR && t.node == NODE_EXCLUDED_DRIVE)
		return strcmp(f.drive, t.drive) ? -EINVAL : tl_action_start(f.drive, ACTION_EXCLUDE, NULL);
	if (f.node == NODE_EXCLUDED_TAPE && t.node == NODE_TAPE)
		return strcmp(f.tape, t.tape) ? -EINVAL : tl_tape_use(f.tape);
	if (f.node == NODE_TAPE && t.node == NODE_EXCLUDED_TAPE)
		return strcmp(f.tape, t.tape) ? -EINVAL : tl_tape_exclude(f.tape);
	if (f.node == NODE_TAPE && t.node == NODE_DRIVE_TAPE) {
		if (! strcmp(t.tape, MOUNT))
			return rename_into_drive(f.tape, t.drive, ACTION_MOUNT);
		return strcmp(f.tape, t.tape) ? -EPERM : rename_into_drive(f.tape, t.drive, ACTION_MOVE);
	}
	/* The source exists from here: the drive is used and holds this cartridge */
	if (f.node == NODE_DRIVE_TAPE && t.node == NODE_TAPE) {
		if (strcmp(f.tape, t.tape))
			return -EINVAL;
		ret = tl_library_can_move_now();
		return ret < 0 ? ret : tl_action_start(f.drive, ACTION_RETURN, f.tape);
	}
	if (f.node == NODE_DRIVE_TAPE && t.node == NODE_DRIVE_TAPE && ! strcmp(f.drive, t.drive)) {
		if (! strcmp(t.tape, MOUNT))
			return rename_into_drive(f.tape, f.drive, ACTION_MOUNT);
		if (! strcmp(t.tape, UNMOUNT))
			return tl_action_start(f.drive, ACTION_UNMOUNT, f.tape);
		/* Another cartridge in the place of this one */
		if (strcmp(f.tape, t.tape))
			return rename_exchange(f.tape, t.tape, f.drive);
	}
	return -EPERM;
}

static int tree_write(void *handle, const char *buf, size_t size, off_t offset, bool isupdatetime, void *ctx)
{
	struct text *t = handle;
	char text[512];
	int ret;
	(void) offset;
	(void) isupdatetime;
	(void) ctx;

	if (! t || ! t->request)
		return -EPERM;
	if (! caller_is_admin())
		return -EACCES;
	if (size >= sizeof(text))
		return -EINVAL;
	memcpy(text, buf, size);
	text[size] = '\0';
	if (t->node == NODE_DRIVE_FORMAT || t->node == NODE_DRIVE_UNFORMAT)
		ret = tl_format_request(t->buf, t->node == NODE_DRIVE_UNFORMAT, text);
	else
		ret = tl_check_request(t->buf, t->node == NODE_DRIVE_ROLLBACK, text);
	return ret < 0 ? ret : 0;
}

/* Nothing is made here. Inside the directory of a volume the answer is the one every
 * access gets while no file system is mounted on it. */
static int refuse(const char *path)
{
	struct where w;

	resolve(path, &w);
	return (w.node == NODE_VOLUME || w.node == NODE_VOLUME_INSIDE) && node_exists(&w) ? -ENXIO : -EPERM;
}

/* The shell truncates the file that it writes a request to */
static int tree_truncate_path(const char *path, off_t length, ltfs_file_id *id, void *ctx)
{
	struct where w;
	(void) length;
	(void) ctx;

	id->uid = id->ino = 0;
	resolve(path, &w);
	if (IS_REQUEST(w.node) && node_exists(&w))
		return caller_is_admin() ? 0 : -EACCES;
	return refuse(path);
}

static int tree_truncate(void *handle, off_t length, void *ctx)
{
	struct text *t = handle;
	(void) length;
	(void) ctx;

	if (! t->request)
		return -EPERM;
	return caller_is_admin() ? 0 : -EACCES;
}

static int tree_create(const char *path, bool isdir, bool readonly, bool overwrite, void **handle, void *ctx)
{
	(void) isdir;
	(void) readonly;
	(void) overwrite;
	(void) handle;
	(void) ctx;
	return refuse(path);
}

/* No name is taken away by a removal: a cartridge and a drive leave by a rename */
static int tree_unlink(const char *path, ltfs_file_id *id, void *ctx)
{
	(void) path;
	(void) ctx;
	id->uid = id->ino = 0;
	return -ENOSYS;
}

static ssize_t tree_read(void *handle, char *buf, size_t size, off_t offset, void *ctx)
{
	struct text *t = handle;
	(void) ctx;

	if (! t || t->dir || t->request || offset < 0 || (size_t) offset >= t->len)
		return 0;
	if (size > t->len - (size_t) offset)
		size = t->len - (size_t) offset;
	memcpy(buf, t->buf + offset, size);
	return (ssize_t) size;
}

static int tree_close(void *handle, bool dirty, bool open_write, bool use_iosched, void *ctx)
{
	struct text *t = handle;
	(void) dirty;
	(void) open_write;
	(void) use_iosched;
	(void) ctx;

	if (t) {
		free(t->buf);
		free(t);
	}
	return 0;
}

/* Nothing is kept between a write and the action it asks for */
static int tree_flush(void *handle, bool closeflag, void *ctx)
{
	(void) handle;
	(void) closeflag;
	(void) ctx;
	return 0;
}

/*
 * The tree of a tape library, for a front end. Errors are errno values as often as codes
 * of libaltfs: a front end maps the codes and passes the rest on. A file that is open when
 * a rename replaces its name is still read and closed: by its handle.
 */
const struct ltfs_fsops tapelib_fsops = {
	.open          = tree_open,
	.create        = tree_create,
	.close         = tree_close,
	.flush         = tree_flush,
	.getattr       = tree_getattr,
	.getattr_path  = tree_getattr_path,
	.readdir       = tree_readdir,
	.read          = tree_read,
	.write         = tree_write,
	.truncate      = tree_truncate,
	.truncate_path = tree_truncate_path,
	.rename        = tree_rename,
	.unlink        = tree_unlink,
};
