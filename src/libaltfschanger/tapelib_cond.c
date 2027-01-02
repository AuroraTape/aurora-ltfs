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
** FILE NAME:       tapelib_cond.c
**
** DESCRIPTION:     What a tape library knows of its cartridges and drives: the judgments, the
**                  overall status, the records, and the decisions that outlive the library.
**
*************************************************************************************
*/

#include "libaltfschanger/tapelib_internal.h"
#include "libaltfschanger/tapelib_cond.h"
#include "libaltfschanger/tapelib_action.h"
#include "libaltfschanger/tapelib_text.h"

/* What this process knows of the volume is stale once a child serves it */
/*
 * The file of the condition record of a cartridge: in the state directory of the library,
 * by the barcode the changer reads.
 * @return false when the cartridge has no record
 */
bool tl_condition_path(struct tapelib *tl, const char *barcode, char *path, size_t size)
{
	if (! tl->state_dir || ! barcode[0])
		return false;
	return (size_t) snprintf(path, size, "%s/%s.cond", tl->state_dir, barcode) < size;
}

/*
 * The file of the record of a drive, in the directory of the records of the cartridges; the
 * suffix keeps the two kinds apart.
 */
bool tl_drive_condition_path(struct tapelib *tl, const char *serial, char *path, size_t size)
{
	if (! tl->state_dir || ! serial[0])
		return false;
	return (size_t) snprintf(path, size, "%s/%s.drive", tl->state_dir, serial) < size;
}

/*
 * Take over what the record of a drive says. The process that serves a volume writes it
 * when the drive fails under it; this process reads it where it shows or checks the drive.
 */
void tl_drive_record_read(struct tapelib *tl, const char *serial)
{
	struct ltfs_drive_condition cond;
	char path[PATH_MAX];
	struct drive *d;

	if (! tl_drive_condition_path(tl, serial, path, sizeof(path)) || ltfs_drive_condition_read(path, &cond) < 0)
		return;
	pthread_mutex_lock(&tl->lock);
	d = tl_drive_record(tl, serial, false);
	if (d) {
		d->dev_error = cond.error;
		d->dev_error_time = cond.error_time;
		d->dev_read_errors = cond.read_errors;
		d->dev_last_read_error = cond.last_read_error;
	}
	pthread_mutex_unlock(&tl->lock);
}

/* The same for every drive whose volume another process serves: only there does the
 * record change without this process */
void tl_drives_records_read(struct tapelib *tl)
{
	char (*serials)[sizeof(((struct drive *) NULL)->serial)] = NULL;
	size_t n = 0, i;
	struct drive *d;

	if (! tl->state_dir)
		return;
	pthread_mutex_lock(&tl->lock);
	for (d = tl->drives; d; d = d->next)
		if (d->child)
			n++;
	if (n)
		serials = calloc(n, sizeof(*serials));
	for (d = tl->drives, i = 0; serials && d && i < n; d = d->next)
		if (d->child)
			strcpy(serials[i++], d->serial);
	pthread_mutex_unlock(&tl->lock);

	for (i = 0; serials && i < n; i++)
		tl_drive_record_read(tl, serials[i]);
	free(serials);
}

/*
 * Can any drive that this mount uses handle the cartridge? The kind of the cartridge is
 * what a drive said of it, which is in its condition record, and what its barcode tells
 * until a drive has seen it. The tape backend of each drive answers. With no drive in use
 * there is nothing to judge by, and no cartridge is left out. Call with the lock held.
 */
static void tape_judge(struct tapelib *tl, struct tape_rec *r)
{
	struct ltfs_condition cond;
	char path[PATH_MAX];
	unsigned drives = 0, able = 0;
	struct drive *d;
	bool known;
	int ret;

	/* What a drive said in an earlier life of the mount is in the record of the cartridge */
	if (! r->cart_type && tl_condition_path(tl, r->barcode, path, sizeof(path)) &&
		ltfs_condition_read(path, &cond) == 0 && cond.media_observed.tv_sec) {
		r->cart_type = (unsigned char) cond.cart_type;
		r->density = (unsigned char) cond.density;
	}
	known = r->cart_type != 0;
	for (d = tl->drives; d; d = d->next) {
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
		ltfsmsg(ACL0040W, r->barcode, known ? "drive" : "barcode");
	r->unsupported = drives && ! able;
	r->by_drive = known;
	/* Left out again, or known now: the word of the user about the barcode has done its work */
	if (r->unsupported || known)
		r->guess_off = false;
}

/*
 * Can this drive use the cartridge? Until a drive has loaded the cartridge, the answer is
 * a guess from the end of its barcode; after that, it is by the cartridge type and the
 * density that the drive told. The backend answers from its table of drives and
 * cartridges: no command is sent. Call with the lock held.
 * @return false only when the drive is known not to take the cartridge
 */
bool tl_tape_fits_drive(struct tapelib *tl, const struct drive *d, const char *barcode)
{
	struct tape_rec *r;

	if (! d || ! d->vol || ! d->vol->device || ! barcode || ! barcode[0])
		return true;
	r = tl_tape_record(tl, barcode);
	/* Taken back into use by the user, who says that the barcode is wrong: the load
	 * finds out */
	if (! r || (! r->cart_type && r->guess_off))
		return true;
	return (r->cart_type
			? tape_is_mountable(d->vol->device, NULL, r->cart_type, r->density)
			: tape_is_mountable(d->vol->device, r->barcode, 0, 0)) != MEDIUM_CANNOT_ACCESS;
}

/* The record of a cartridge, made and judged when it is seen first. Call with the lock held. */
struct tape_rec *tl_tape_record(struct tapelib *tl, const char *barcode)
{
	const unsigned char *c;
	struct tape_rec *r;
	unsigned h = 5381;

	for (c = (const unsigned char *) barcode; *c; c++)
		h = h * 33 + *c;
	h %= TAPE_BUCKETS;
	for (r = tl->tapes[h]; r; r = r->next)
		if (! strcmp(r->barcode, barcode))
			return r;
	if (! barcode[0] || strlen(barcode) >= sizeof(r->barcode))
		return NULL;
	r = calloc(1, sizeof(*r));
	if (! r)
		return NULL;
	strcpy(r->barcode, barcode);
	r->next = tl->tapes[h];
	tl->tapes[h] = r;
	tape_judge(tl, r);
	return r;
}

/* The drives changed: every cartridge is judged again. Call with the lock held. */
void tl_tape_judge_all(struct tapelib *tl)
{
	struct tape_rec *r;
	size_t i;

	for (i = 0; i < TAPE_BUCKETS; i++)
		for (r = tl->tapes[i]; r; r = r->next)
			tape_judge(tl, r);
}

/* A drive has the cartridge and says what it is. @return true when no drive can handle it */
bool tl_tape_judge_again(struct tapelib *tl, const char *barcode, struct ltfs_volume *vol)
{
	struct tc_drive_param param;
	struct tape_rec *r;
	bool unsupported;

	memset(&param, 0, sizeof(param));
	if (tape_get_params(vol->device, &param) < 0)
		param.cart_type = 0;
	pthread_mutex_lock(&tl->lock);
	r = tl_tape_record(tl, barcode);
	if (r && param.cart_type) {
		r->cart_type = param.cart_type;
		r->density = param.density;
	}
	if (r)
		tape_judge(tl, r);
	unsupported = r && r->unsupported;
	pthread_mutex_unlock(&tl->lock);
	return unsupported;
}

bool tl_tape_is_unsupported(struct tapelib *tl, const char *barcode, bool *by_drive)
{
	struct tape_rec *r;
	bool unsupported;

	pthread_mutex_lock(&tl->lock);
	r = tl_tape_record(tl, barcode);
	unsupported = r && r->unsupported;
	if (by_drive)
		*by_drive = r && r->by_drive;
	pthread_mutex_unlock(&tl->lock);
	return unsupported;
}

/* What a drive said the cartridge is; false until one did */
bool tl_tape_kind(struct tapelib *tl, const char *barcode, unsigned *cart_type, unsigned *density)
{
	struct tape_rec *r;
	bool known;

	pthread_mutex_lock(&tl->lock);
	r = barcode[0] ? tl_tape_record(tl, barcode) : NULL;
	known = r && r->cart_type;
	if (known) {
		*cart_type = r->cart_type;
		*density = r->density;
	}
	pthread_mutex_unlock(&tl->lock);
	return known;
}

/* Did a request take the cartridge out of use? */
bool tl_tape_is_out(struct tapelib *tl, const char *barcode)
{
	struct tape_out *o;

	pthread_mutex_lock(&tl->lock);
	for (o = tl->tapes_out; o && strcmp(o->barcode, barcode); o = o->next)
		;
	pthread_mutex_unlock(&tl->lock);
	return o != NULL;
}

/* Left out for a reason that is of the barcode, not of the element it is in */
bool tl_tape_is_left_out(struct tapelib *tl, const char *barcode)
{
	return tl_tape_is_unsupported(tl, barcode, NULL) || tl_tape_is_out(tl, barcode);
}

/* Not used by this mount: it is under excluded/tapes, and no operation takes it */
bool tl_tape_is_excluded(struct tapelib *tl, const struct changer_tape *tape)
{
	return ! tape->barcode[0] || tape->base_state == CHANGER_TAPE_CLEANING ||
		tl_tape_is_left_out(tl, tape->barcode);
}

/* Call with the lock held. @return false without memory */
static bool tape_out_add(struct tapelib *tl, const char *barcode)
{
	struct tape_out *o;

	for (o = tl->tapes_out; o; o = o->next)
		if (! strcmp(o->barcode, barcode))
			return true;
	if (! barcode[0] || strlen(barcode) >= sizeof(o->barcode) || ! (o = calloc(1, sizeof(*o))))
		return false;
	strcpy(o->barcode, barcode);
	o->next = tl->tapes_out;
	tl->tapes_out = o;
	return true;
}

/*
 * tapes/<BARCODE> to excluded/tapes/: this mount leaves the cartridge alone from now on,
 * in every later life too, and also when the cartridge leaves the library and comes back.
 * A cartridge in a drive, or one that an operation has, goes back to its slot first.
 */
int tl_tape_exclude(struct tapelib *tl, const char *barcode)
{
	struct changer_tape tape;
	struct drive *d;
	int ret;

	ret = changer_find_tape(tl->ch, barcode, &tape);
	if (ret < 0)
		return ret == -LTFS_BARCODE_AMBIGUOUS ? ret : -LTFS_BARCODE_NOT_FOUND;
	if (tape.where == CHANGER_ELEMENT_DATA_TRANSFER)
		return -LTFS_TAPE_IN_DRIVE;
	pthread_mutex_lock(&tl->lock);
	ret = tl->stop ? -LTFS_LIBRARY_STOPPING : 0;
	for (d = tl->drives; d && ret == 0; d = d->next)
		if (tl_drive_action_has(d, barcode))
			ret = -LTFS_TAPE_ACTION_RUNNING;
	if (ret == 0 && ! tape_out_add(tl, barcode))
		ret = -LTFS_NO_MEMORY;
	pthread_mutex_unlock(&tl->lock);
	if (ret == 0) {
		ltfsmsg(ACL0044I, barcode, "out of use");
		tl_decisions_save(tl);
	}
	return ret;
}

/*
 * excluded/tapes/<BARCODE> to tapes/: the user takes back the request that left the
 * cartridge out, or says that the barcode is wrong about the kind of the cartridge, which
 * the next load finds out. What a drive said stands.
 */
int tl_tape_use(struct tapelib *tl, const char *barcode)
{
	struct changer_tape tape;
	struct tape_out *o, **link;
	struct tape_rec *r;
	bool taken_back = false;
	int ret = -LTFS_TAPE_NOT_TAKEN_BACK;

	/* A cleaning cartridge is no volume, whatever its barcode says of its kind */
	if (changer_find_tape(tl->ch, barcode, &tape) == 0 && tape.base_state == CHANGER_TAPE_CLEANING)
		return -LTFS_CLEANING_CARTRIDGE;
	pthread_mutex_lock(&tl->lock);
	for (link = &tl->tapes_out; (o = *link) != NULL; link = &o->next) {
		if (! strcmp(o->barcode, barcode)) {
			*link = o->next;
			free(o);
			taken_back = true;
			ret = 0;
			break;
		}
	}
	r = tl_tape_record(tl, barcode);
	if (r && r->unsupported && ! r->by_drive) {
		r->unsupported = false;
		ret = 0;
	}
	/* Until a drive has told the kind, the guess from the barcode stops no move into a
	 * drive either */
	if (r && ret == 0 && ! r->cart_type)
		r->guess_off = true;
	pthread_mutex_unlock(&tl->lock);
	if (taken_back) {
		ltfsmsg(ACL0044I, barcode, "back in use");
		tl_decisions_save(tl);
	}
	return ret;
}

/*
 * Ask the drive about itself after an operation, while this process is the one that
 * talks to it: not while a child serves its volume. Nothing asks it between operations.
 */
void tl_drive_observe(struct tapelib *tl, struct drive *d, int result)
{
	struct ltfs_drive_condition cond;
	struct ltfs_volume *vol;
	char path[PATH_MAX];
	uint64_t alert = 0;
	enum tapelib_action action;
	bool ask, known, recorded, changed = false;

	/* What the operation, or the volume that it ended, left in the record of the drive */
	recorded = tl_drive_condition_path(tl, d->serial, path, sizeof(path));
	tl_drive_record_read(tl, d->serial);

	pthread_mutex_lock(&tl->lock);
	action = d->action;
	vol = d->vol;
	ask = vol && action != TAPELIB_ACTION_EXCLUDE && d->volume == TAPELIB_VOL_NONE && ! d->child;
	pthread_mutex_unlock(&tl->lock);

	known = ask && tape_get_tape_alert(vol->device, &alert) == 0;

	pthread_mutex_lock(&tl->lock);
	if (known) {
		d->dev_alert = alert;
		get_current_timespec(&d->dev_observed);
	}
	if (action == TAPELIB_ACTION_USE || action == TAPELIB_ACTION_EXCLUDE) {
		/* Opened again, or given up: the place where somebody decides that it is well */
		d->dev_error = 0;
		memset(&d->dev_error_time, 0, sizeof(d->dev_error_time));
		d->dev_read_errors = 0;
		memset(&d->dev_last_read_error, 0, sizeof(d->dev_last_read_error));
		if (action == TAPELIB_ACTION_EXCLUDE || result < 0) {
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
	pthread_mutex_unlock(&tl->lock);

	/* Kept for the next life of the mount: the error stays until the drive is opened
	 * again by a request, not by a restart */
	if (changed && recorded)
		ltfs_drive_condition_write(path, &cond);
}

/* The changer moves no cartridge while it does not answer or its tables are in doubt */
int tl_library_can_move(const struct changer_inventory *inv)
{
	return inv->ready && ! inv->stale ? 0 : -LTFS_CHANGER_NOT_READY;
}

int tl_library_can_move_now(struct tapelib *tl)
{
	struct changer_inventory inv;
	int ret;

	if (changer_inventory(tl->ch, &inv) < 0)
		return -LTFS_CHANGER_NO_ANSWER;
	ret = tl_library_can_move(&inv);
	changer_inventory_free(&inv);
	return ret;
}

enum tapelib_library_status tl_library_overall(struct tapelib *tl, const struct changer_inventory *inv)
{
	bool stop;

	pthread_mutex_lock(&tl->lock);
	stop = tl->stop;
	pthread_mutex_unlock(&tl->lock);
	if (stop)
		return TAPELIB_LIBRARY_STOPPING;
	if (! inv->ready)
		return TAPELIB_LIBRARY_NOT_READY;
	if (inv->stale)
		return TAPELIB_LIBRARY_STALE;
	return TAPELIB_LIBRARY_AVAILABLE;
}

enum tapelib_drive_status tl_drive_overall(const struct changer_drive *d, const struct drive *rec,
									const struct changer_inventory *inv)
{
	size_t i, cleaners = 0;

	bool open_failed = ! rec->used && rec->last_action == TAPELIB_ACTION_USE && rec->last_result;

	if (! rec->used && ! open_failed)
		return TAPELIB_DRIVE_EXCLUDED;
	if (! d->accessible || d->exception)
		return TAPELIB_DRIVE_INACCESSIBLE;
	if (open_failed)
		return TAPELIB_DRIVE_OPEN_FAILED;
	if (rec->dev_error)
		return TAPELIB_DRIVE_DEVICE_ERROR;
	/* The cartridge is still there after a return that failed */
	if (d->full && rec->last_action == TAPELIB_ACTION_RETURN && rec->last_result)
		return TAPELIB_DRIVE_STUCK;
	/*
	 * Cleaning is left to the library, which does it when the drive is empty. The drive
	 * stays in need of it only when the library has no cleaning cartridge.
	 */
	for (i = 0; i < inv->n_tapes; i++)
		if (tl_is_cleaning(&inv->tapes[i]))
			cleaners++;
	if (! d->full && (rec->dev_alert & ALERT_CLEAN) && ! cleaners)
		return TAPELIB_DRIVE_NEED_CLEANING;
	return TAPELIB_DRIVE_AVAILABLE;
}

bool tl_is_cleaning(const struct changer_tape *tape)
{
	return tape->base_state == CHANGER_TAPE_CLEANING;
}

enum tapelib_tape_status tl_tape_overall(const struct changer_tape *tape, const struct ltfs_condition *c,
								   bool unsupported)
{
	bool format = c->format_observed.tv_sec != 0;
	int mount = c->mount_result < 0 ? -c->mount_result : c->mount_result;

	/* Not used at all, not reachable, not told apart */
	if (! tape->barcode[0] || tl_is_cleaning(tape) || unsupported)
		return TAPELIB_TAPE_EXCLUDED;
	if (tape->base_state == CHANGER_TAPE_NOT_ACCESSIBLE)
		return TAPELIB_TAPE_INACCESSIBLE;
	if (tape->state == CHANGER_TAPE_DUPLICATE)
		return TAPELIB_TAPE_DUPLICATED;

	/* What was written cannot be read: worse than a tape that cannot be written */
	if (c->media_observed.tv_sec && c->read_errors)
		return TAPELIB_TAPE_READ_ERROR;
	if (format && ! mount && IS_DOUBLE_WRITE_PERM(c->lock))
		return TAPELIB_TAPE_WRITE_ERROR;
	if (format && ! mount && IS_SINGLE_WRITE_PERM(c->lock))
		return TAPELIB_TAPE_WRITE_FENCED;

	if (format && mount) {
		switch (mount) {
			/* Without its key a tape does not even show its label: before NEED_FORMAT */
			case EDEV_CRYPTO_ERROR:
			case EDEV_KEY_SERVICE_ERROR:
			case EDEV_KEY_CHANGE_DETECTED:
			case EDEV_KEY_REQUIRED:
				return TAPELIB_TAPE_UNDECRYPTABLE;
			case LTFS_LABEL_POSSIBLE_VALID:
				return TAPELIB_TAPE_NEED_HBA_CHECK;
			case LTFS_NOT_PARTITIONED:
			case LTFS_LABEL_INVALID:
				return TAPELIB_TAPE_NEED_FORMAT;
			case LTFS_INDEX_INVALID:
			case LTFS_INCONSISTENT:
			case LTFS_BOTH_EOD_MISSING:
			case LTFS_NO_INDEX:
				return TAPELIB_TAPE_NEED_RECOVERY;
			default:
				return TAPELIB_TAPE_MOUNT_FAILED;
		}
	}
	if (! format)
		return TAPELIB_TAPE_NOT_MOUNTED_YET;
	/* The index in memory did not reach the tape */
	if (c->write_failed || (c->unmounted && c->unmount_result))
		return TAPELIB_TAPE_NEED_RECOVERY;

	if (c->dp_space == CONDITION_SPACE_NONE)
		return TAPELIB_TAPE_FULL;
	if (c->dp_space == CONDITION_SPACE_LESS)
		return TAPELIB_TAPE_METADATA_WRITABLE;
	if (c->lock == LOCKED_MAM || c->lock == PERMLOCKED_MAM || c->write_protect)
		return TAPELIB_TAPE_WRITE_PROTECTED;
	return TAPELIB_TAPE_WRITABLE;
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
const char *tl_format_of_medium(unsigned cart_type, unsigned density)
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
const char *tl_format_of_barcode(const char *barcode)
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
 * The condition record of the cartridge, which the process that held the drive wrote.
 * All zero, which is "not observed", for a cartridge that was never in a drive of this mount.
 */
void tl_tape_condition(struct tapelib *tl, const char *barcode, enum tapelib_volume volume, struct ltfs_condition *cond)
{
	char path[PATH_MAX];

	if (! tl_condition_path(tl, barcode, path, sizeof(path)) || ltfs_condition_read(path, cond) < 0)
		memset(cond, 0, sizeof(*cond));
	/* In service without a volume: the process ended without an unmount, and nobody has
	 * looked at the format since. The next mount does. What is known of the medium stays. */
	if (cond->in_service && volume == TAPELIB_VOL_NONE)
		memset(&cond->format_observed, 0, sizeof(cond->format_observed));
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
void tl_records_sweep(struct tapelib *tl)
{
	static struct ltfs_timespec swept;
	struct ltfs_timespec read_at;
	struct changer_inventory inv;
	struct tape_rec *r, **link;
	char path[PATH_MAX], barcode[CHANGER_VOLTAG_MAX + 1];
	struct dirent *e;
	size_t i, labeled, len;
	DIR *dir;

	/* A cartridge leaves the tables only when the whole library is read again */
	pthread_mutex_lock(&tl->sweep_lock);
	changer_inventory_time(tl->ch, &read_at);
	if ((read_at.tv_sec == swept.tv_sec && read_at.tv_nsec == swept.tv_nsec) ||
		changer_inventory(tl->ch, &inv) < 0) {
		pthread_mutex_unlock(&tl->sweep_lock);
		return;
	}
	labeled = inv.n_tapes - inv.n_unlabeled;
	/* Tables in doubt: looked at again when they are read the next time */
	if (! inv.ready || inv.stale) {
		changer_inventory_free(&inv);
		pthread_mutex_unlock(&tl->sweep_lock);
		return;
	}

	/* The labeled cartridges are sorted by barcode */
#define IN_LIBRARY(name) (bsearch((name), inv.tapes, labeled, sizeof(inv.tapes[0]), barcode_cmp) != NULL)
	pthread_mutex_lock(&tl->lock);
	for (i = 0; i < TAPE_BUCKETS; i++) {
		for (link = &tl->tapes[i]; (r = *link) != NULL; ) {
			if (IN_LIBRARY(r->barcode)) {
				link = &r->next;
			} else {
				*link = r->next;
				free(r);
			}
		}
	}
	pthread_mutex_unlock(&tl->lock);

	dir = tl->state_dir ? opendir(tl->state_dir) : NULL;
	while (dir && (e = readdir(dir)) != NULL) {
		len = strlen(e->d_name);
		if (len <= 5 || len - 5 >= sizeof(barcode) || strcmp(e->d_name + len - 5, ".cond"))
			continue;
		memcpy(barcode, e->d_name, len - 5);
		barcode[len - 5] = '\0';
		if (IN_LIBRARY(barcode) || ! tl_condition_path(tl, barcode, path, sizeof(path)))
			continue;
		if (unlink(path) == 0)
			ltfsmsg(ACL0024I, barcode);
	}
	if (dir)
		closedir(dir);
#undef IN_LIBRARY

	swept = inv.inventory_time;
	changer_inventory_free(&inv);
	pthread_mutex_unlock(&tl->sweep_lock);
}

/*
 * The decisions that requests made and that outlive the mount: which drives are used, and
 * which cartridges are left out. One JSON object on a line, in the state directory of the
 * library. What the mount works out by itself is not here.
 */
#define DECISIONS_FILE "decisions.jsonl"

void tl_decisions_save(struct tapelib *tl)
{
	char path[PATH_MAX], tmp[PATH_MAX];
	struct text t = { NULL, 0, 0, false, false };
	struct tape_out *o;
	struct drive *d;
	int fd, err = 0;

	if (! tl->state_dir ||
		(size_t) snprintf(path, sizeof(path), "%s/%s", tl->state_dir, DECISIONS_FILE) >= sizeof(path) ||
		(size_t) snprintf(tmp, sizeof(tmp), "%s.tmp", path) >= sizeof(tmp))
		return;

	pthread_mutex_lock(&tl->save_lock);
	tl_text_add(&t, "{\"schema\":1}\n");
	pthread_mutex_lock(&tl->lock);
	for (d = tl->drives; d; d = d->next)
		if (d->decided)
			tl_text_add(&t, "{\"drive\":\"%s\",\"used\":%s}\n", d->serial, d->wanted ? "true" : "false");
	for (o = tl->tapes_out; o; o = o->next)
		tl_text_add(&t, "{\"tape\":\"%s\",\"excluded\":true}\n", o->barcode);
	pthread_mutex_unlock(&tl->lock);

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
		ltfsmsg(ACL0043W, path, err);
	free(t.buf);
	pthread_mutex_unlock(&tl->save_lock);
}

/* At the start, before a drive is opened. A line that is not understood is passed over. */
void tl_decisions_load(struct tapelib *tl)
{
	char path[PATH_MAX], line[256], name[CHANGER_VOLTAG_MAX + 1], value[8];
	struct drive *d;
	FILE *f;

	if (! tl->state_dir ||
		(size_t) snprintf(path, sizeof(path), "%s/%s", tl->state_dir, DECISIONS_FILE) >= sizeof(path))
		return;
	f = fopen(path, "re");
	if (! f)
		return;
	while (fgets(line, sizeof(line), f)) {
		if (sscanf(line, "{\"drive\":\"%32[^\"]\",\"used\":%7[a-z]}", name, value) == 2 &&
			strlen(name) < sizeof(d->serial)) {
			d = tl_drive_record(tl, name, true);
			if (d) {
				d->decided = true;
				d->wanted = ! strcmp(value, "true");
			}
		} else if (sscanf(line, "{\"tape\":\"%32[^\"]\",\"excluded\":%7[a-z]}", name, value) == 2 &&
				   ! strcmp(value, "true")) {
			tape_out_add(tl, name);
		}
	}
	fclose(f);
}
