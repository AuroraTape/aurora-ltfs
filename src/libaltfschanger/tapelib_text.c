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
** FILE NAME:       tapelib_text.c
**
** DESCRIPTION:     The texts of a tape library: the JSON that a read of its tree gives, and
**                  the requests that a write to it makes.
**
*************************************************************************************
*/

#include "libaltfschanger/tapelib_internal.h"
#include "libaltfschanger/tapelib_cond.h"
#include "libaltfschanger/tapelib_action.h"
#include "libaltfschanger/tapelib_text.h"

static void text_checked(struct text *t, const struct drive *d);

const char *tl_volume_name(enum volume volume)
{
	switch (volume) {
		case VOL_MOUNTING:   return "mounting";
		case VOL_MOUNTED:    return "mounted";
		case VOL_UNMOUNTING: return "unmounting";
		default:             return "";
	}
}

const char *tl_action_name(enum action action)
{
	switch (action) {
		case ACTION_USE:     return "use";
		case ACTION_EXCLUDE: return "exclude";
		case ACTION_MOVE:    return "move";
		case ACTION_RETURN:  return "return";
		case ACTION_MOUNT:   return "mount";
		case ACTION_UNMOUNT: return "unmount";
		case ACTION_FORMAT:  return "format";
		case ACTION_UNFORMAT: return "unformat";
		case ACTION_CHECK:   return "check";
		case ACTION_ROLLBACK: return "rollback";
		case ACTION_LIST:     return "list";
		case ACTION_EXCHANGE: return "exchange";
		case ACTION_SERVE:   return "serve";
		default:          return "";
	}
}

void tl_text_add(struct text *t, const char *fmt, ...)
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

/* The comma before a member, unless it is the first one of its object or of the line */
static void json_sep(struct text *t)
{
	if (t->buf && t->len && t->buf[t->len - 1] != '{' && t->buf[t->len - 1] != '\n')
		tl_text_add(t, ",");
}

static void json_key(struct text *t, const char *key)
{
	json_sep(t);
	if (key)
		tl_text_add(t, "\"%s\":", key);
}

void tl_json_open(struct text *t, const char *key)
{
	json_key(t, key);
	tl_text_add(t, "{");
}

void tl_json_close(struct text *t)
{
	tl_text_add(t, "}");
}

/* An empty string is no value */
void tl_json_str(struct text *t, const char *key, const char *value)
{
	const unsigned char *c;

	json_key(t, key);
	if (! value || ! value[0]) {
		tl_text_add(t, "null");
		return;
	}
	tl_text_add(t, "\"");
	for (c = (const unsigned char *) value; *c; c++) {
		if (*c == '"' || *c == '\\')
			tl_text_add(t, "\\%c", *c);
		else if (*c < 0x20)
			tl_text_add(t, "\\u%04x", *c);
		else
			tl_text_add(t, "%c", *c);
	}
	tl_text_add(t, "\"");
}

/* An array of names; the ones that are NULL are left out */
static void json_names(struct text *t, const char *key, const char *const *names, size_t n)
{
	size_t i;

	json_key(t, key);
	tl_text_add(t, "[");
	for (i = 0; i < n; i++) {
		if (! names[i])
			continue;
		if (t->buf && t->len && t->buf[t->len - 1] != '[')
			tl_text_add(t, ",");
		tl_text_add(t, "\"%s\"", names[i]);
	}
	tl_text_add(t, "]");
}

void tl_json_int(struct text *t, const char *key, long long value)
{
	json_key(t, key);
	tl_text_add(t, "%lld", value);
}

void tl_json_null(struct text *t, const char *key)
{
	json_key(t, key);
	tl_text_add(t, "null");
}

static void json_bool(struct text *t, const char *key, bool value)
{
	json_key(t, key);
	tl_text_add(t, value ? "true" : "false");
}

void tl_json_time(struct text *t, const char *key, const struct ltfs_timespec *ts)
{
	char when[32] = "";
	struct tm tm;

	if (ts->tv_sec && ltfs_gmtime(&ts->tv_sec, &tm))
		strftime(when, sizeof(when), "%Y-%m-%dT%H:%M:%SZ", &tm);
	tl_json_str(t, key, when);
}

/* ASC/ASCQ of an element that reported an exception */
static void json_exception(struct text *t, bool exception, uint8_t asc, uint8_t ascq)
{
	char code[8];

	snprintf(code, sizeof(code), "%02X/%02X", asc, ascq);
	tl_json_str(t, "exception", exception ? code : NULL);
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

static void json_overall(struct text *t, struct overall o)
{
	tl_json_str(t, "status", o.status);
	tl_json_str(t, "severity", o.severity);
}

/* "available_actions": the operations that a rename would be taken for now */
static void text_drive_available(struct tapelib *tl, struct text *t, const struct changer_drive *d, const struct drive *rec,
							   const struct changer_inventory *inv)
{
	const char *names[7];
	bool volume = d->full && d->barcode[0];

	names[0] = tl_action_possible(tl, d->serial, ACTION_USE, NULL) ? "use" : NULL;
	names[1] = tl_action_possible(tl, d->serial, ACTION_EXCLUDE, NULL) ? "exclude" : NULL;
	/* It can take a cartridge */
	names[2] = rec->used && ! d->full && tl_library_can_move(inv) == 0 &&
		tl_action_possible(tl, d->serial, ACTION_MOVE, NULL) ? "load" : NULL;
	/* The cartridge in it can be formatted; the text of the cartridge says whether it may */
	names[3] = volume && tl_action_possible(tl, d->serial, ACTION_FORMAT, d->barcode) ? "format" : NULL;
	names[4] = volume && tl_action_possible(tl, d->serial, ACTION_CHECK, d->barcode) ? "check" : NULL;
	names[5] = volume && tl_action_possible(tl, d->serial, ACTION_ROLLBACK, d->barcode) ? "rollback" : NULL;
	names[6] = volume && tl_action_possible(tl, d->serial, ACTION_UNFORMAT, d->barcode) ? "unformat" : NULL;
	json_names(t, "available_actions", names, 7);
}

static void text_tape_available(struct tapelib *tl, struct text *t, const struct changer_tape *tape,
							  const struct changer_inventory *inv, const struct ltfs_condition *cond)
{
	const char *names[11] = { NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL };
	bool read_error = cond->media_observed.tv_sec && cond->read_errors;
	int can_move = tl_library_can_move(inv);
	bool excluded = tl_tape_is_excluded(tl, tape), by_drive = false, busy;
	const struct changer_drive *d;
	struct drive *rec;
	size_t i;

	/* A barcode that two cartridges carry names neither of them */
	for (i = 0; i < inv->n_drives && tape->barcode[0] && tape->state != CHANGER_TAPE_DUPLICATE; i++) {
		d = &inv->drives[i];
		if (! d->serial[0] || ! tl_drive_is_used(tl, d->serial))
			continue;
		/* What is excluded goes into no drive; out of one it still does */
		if (! excluded && tl_check_into_drive(tape, d, false, can_move) == 0 &&
			tl_action_possible(tl, d->serial, ACTION_MOVE, tape->barcode))
			names[0] = "move";
		if (! excluded && tl_check_into_drive(tape, d, true, can_move) == 0 &&
			tl_action_possible(tl, d->serial, ACTION_MOUNT, tape->barcode))
			names[1] = "mount";
		/* Into the place of the cartridge that a drive holds */
		if (! excluded && can_move == 0 && d->full && d->barcode[0] &&
			tape->where == CHANGER_ELEMENT_STORAGE && tape->state == CHANGER_TAPE_AVAILABLE &&
			tl_action_possible(tl, d->serial, ACTION_EXCHANGE, d->barcode))
			names[7] = "exchange";
		if (tape->where == CHANGER_ELEMENT_DATA_TRANSFER && tape->address == d->address) {
			if (tl_action_possible(tl, d->serial, ACTION_UNMOUNT, tape->barcode))
				names[2] = "unmount";
			if (can_move == 0 && tl_action_possible(tl, d->serial, ACTION_RETURN, tape->barcode))
				names[3] = "return";
			/* Not a cartridge with a read error: it is copied away, not used again */
			if (! read_error && tl_action_possible(tl, d->serial, ACTION_FORMAT, tape->barcode))
				names[6] = "format";
			if (! read_error && tl_action_possible(tl, d->serial, ACTION_CHECK, tape->barcode))
				names[8] = "check";
			if (! read_error && tl_action_possible(tl, d->serial, ACTION_ROLLBACK, tape->barcode))
				names[9] = "rollback";
			if (! read_error && tl_action_possible(tl, d->serial, ACTION_UNFORMAT, tape->barcode))
				names[10] = "unformat";
		}
	}
	/* Taken back into use: what a request left out, and what the barcode alone did */
	if (tape->barcode[0] && ! tl_is_cleaning(tape) &&
		(tl_tape_is_out(tl, tape->barcode) || (tl_tape_is_unsupported(tl, tape->barcode, &by_drive) && ! by_drive)))
		names[4] = "use";
	/* Left out by a request: from a slot, and not under an operation */
	pthread_mutex_lock(&tl->lock);
	busy = tl->stop;
	for (rec = tl->drives; rec && ! busy; rec = rec->next)
		busy = tl_drive_action_has(rec, tape->barcode);
	pthread_mutex_unlock(&tl->lock);
	if (! excluded && ! busy && tape->where != CHANGER_ELEMENT_DATA_TRANSFER &&
		tape->state != CHANGER_TAPE_DUPLICATE)
		names[5] = "exclude";
	json_names(t, "available_actions", names, 11);
}

static void text_library(struct tapelib *tl, struct text *t, const struct changer_inventory *inv)
{
	const char *names[1];
	unsigned actions, volumes;
	bool stop;

	pthread_mutex_lock(&tl->lock);
	actions = tl->actions;
	volumes = tl->children;
	stop = tl->stop;
	pthread_mutex_unlock(&tl->lock);

	tl_json_open(t, NULL);
	tl_json_int(t, "schema", TEXT_SCHEMA);
	json_overall(t, tl_library_overall(tl, inv));
	tl_json_str(t, "serial", inv->info.serial_number);

	tl_json_open(t, "altfs");
	json_bool(t, "stopping", stop);
	tl_json_int(t, "running_actions", actions);
	tl_json_int(t, "volumes", volumes);
	names[0] = REFRESH;
	json_names(t, "available_actions", names, stop ? 0 : 1);
	tl_json_close(t);

	tl_json_open(t, "changer");
	tl_json_str(t, "vendor", inv->info.vendor);
	tl_json_str(t, "model", inv->info.model);
	tl_json_str(t, "product_rev", inv->info.product_rev);
	json_bool(t, "ready", inv->ready);
	/* An EDEV_* code */
	if (inv->ready)
		tl_json_null(t, "not_ready_reason");
	else
		tl_json_int(t, "not_ready_reason", inv->not_ready_reason < 0 ? -inv->not_ready_reason : inv->not_ready_reason);
	json_bool(t, "stale", inv->stale);
	tl_json_time(t, "inventory_time", &inv->inventory_time);
	tl_json_int(t, "tapes", inv->n_tapes - inv->n_unlabeled);
	tl_json_int(t, "unlabeled", inv->n_unlabeled);
	tl_json_int(t, "drives", inv->n_drives);
	tl_json_int(t, "storage_free", inv->storage_free);
	tl_json_int(t, "storage_unusable", inv->storage_unusable);
	tl_json_int(t, "ie_free", inv->ie_free);
	tl_json_close(t);

	tl_json_close(t);
	tl_text_add(t, "\n");
}

static void text_drive(struct tapelib *tl, struct text *t, const struct changer_drive *d, const struct changer_inventory *inv)
{
	char devname[PATH_MAX], alert[17];
	struct drive rec;

	tl_drive_snapshot(tl, d->serial, &rec, devname, sizeof(devname));
	tl_json_open(t, NULL);
	tl_json_int(t, "schema", TEXT_SCHEMA);
	json_overall(t, tl_drive_overall(d, &rec, inv));
	tl_json_str(t, "serial", d->serial);

	tl_json_open(t, "altfs");
	json_bool(t, "used", rec.used);
	tl_json_str(t, "devname", devname);
	/* The operation that runs now, and how the one before ended (an LTFS error code, 0 is success) */
	tl_json_str(t, "action", tl_action_name(rec.action));
	tl_json_str(t, "action_tape", rec.action_tape);
	tl_json_str(t, "last_action", tl_action_name(rec.last_action));
	tl_json_str(t, "last_tape", rec.last_tape);
	if (rec.last_action)
		tl_json_int(t, "last_result", rec.last_result);
	else
		tl_json_null(t, "last_result");
	tl_json_time(t, "last_finished", &rec.last_finished);
	/* The volume of the cartridge in the drive, and the process that serves it */
	tl_json_str(t, "volume", tl_volume_name(rec.volume));
	if (rec.child)
		tl_json_int(t, "volume_pid", rec.child);
	else
		tl_json_null(t, "volume_pid");
	text_checked(t, &rec);
	text_drive_available(tl, t, d, &rec, inv);
	tl_json_close(t);

	tl_json_open(t, "changer");
	tl_json_int(t, "address", d->address);
	json_bool(t, "full", d->full);
	/* null with full: a cartridge without a barcode */
	tl_json_str(t, "tape", d->full ? d->barcode : NULL);
	json_bool(t, "accessible", d->accessible);
	json_exception(t, d->exception, d->asc, d->ascq);
	tl_json_close(t);

	/* What the drive said of itself after the last operation of this process on it, and
	 * what went wrong in it, here or under the process that served its volume */
	tl_json_open(t, "device");
	tl_json_time(t, "observed", &rec.dev_observed);
	if (rec.dev_observed.tv_sec) {
		snprintf(alert, sizeof(alert), "%016" PRIx64, rec.dev_alert);
		tl_json_str(t, "tape_alert", alert);
		json_bool(t, "cleaning_requested", (rec.dev_alert & ALERT_CLEAN) != 0);
	} else {
		tl_json_null(t, "tape_alert");
		tl_json_null(t, "cleaning_requested");
	}
	if (rec.dev_error)
		tl_json_int(t, "error", rec.dev_error);
	else
		tl_json_null(t, "error");
	tl_json_time(t, "error_time", &rec.dev_error_time);
	tl_json_int(t, "read_errors", rec.dev_read_errors);
	tl_json_time(t, "last_read_error", &rec.dev_last_read_error);
	tl_json_close(t);

	tl_json_close(t);
	tl_text_add(t, "\n");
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
 * libaltfs reports it. The drive is a copy, or tl->lock is held.
 */
static void text_checked(struct text *t, const struct drive *d)
{
	const struct ltfs_check_result *r;

	if (! d || ! d->checked.action) {
		tl_json_null(t, "check");
		return;
	}
	r = &d->checked.result;
	tl_json_open(t, "check");
	tl_json_str(t, "action", tl_action_name(d->checked.action));
	tl_json_str(t, "tape", d->checked.tape);
	tl_json_str(t, "drive", d->serial);
	tl_json_int(t, "result", d->checked.code);
	tl_json_str(t, "verdict", r->verdict == LTFS_CHECK_CONSISTENT ? "consistent"
			 : r->verdict == LTFS_CHECK_CORRECTED ? "corrected" : "failed");
	tl_json_str(t, "stage", check_stage_name(r->stage));
	if (d->checked.action == ACTION_LIST) {
		/* The indexes themselves are in rollback-points of the drive */
		tl_json_int(t, "points", d->checked.n_points);
	} else if (d->checked.action == ACTION_ROLLBACK) {
		tl_json_int(t, "generation", d->checked.opts.generation);
		json_bool(t, "erase_history", d->checked.opts.erase_history);
		json_bool(t, "dry_run", d->checked.opts.dry_run);
		json_bool(t, "current", r->current);
		if (d->checked.has_point)
			tl_json_int(t, "point_generation", d->checked.point_generation);
		else
			tl_json_null(t, "point_generation");
	} else {
		json_bool(t, "deep_recovery", d->checked.opts.deep_recovery);
		json_bool(t, "full_recovery", d->checked.opts.recover_blocks);
		json_bool(t, "eod_recovered", r->eod_recovered);
	}
	tl_json_str(t, "lock", r->labels_read ? ltfs_condition_lock_name(r->volume_lock) : NULL);
	tl_json_str(t, "eod_ip", eod_name(r->eod_ip));
	tl_json_str(t, "eod_dp", eod_name(r->eod_dp));
	if (r->generation_before)
		tl_json_int(t, "generation_before", r->generation_before);
	else
		tl_json_null(t, "generation_before");
	if (r->generation_after)
		tl_json_int(t, "generation_after", r->generation_after);
	else
		tl_json_null(t, "generation_after");
	if (r->readonly_ip <= 0)
		tl_json_int(t, "readonly_ip", -r->readonly_ip);
	else
		tl_json_null(t, "readonly_ip");
	if (r->readonly_dp <= 0)
		tl_json_int(t, "readonly_dp", -r->readonly_dp);
	else
		tl_json_null(t, "readonly_dp");
	tl_json_time(t, "finished", &d->checked.finished);
	tl_json_close(t);
}

static void text_tape_action(struct tapelib *tl, struct text *t, const char *barcode)
{
	static const struct ltfs_timespec never;
	struct drive *d, *last = NULL, *checked = NULL;
	const char *action = "", *action_drive = "";

	pthread_mutex_lock(&tl->lock);
	for (d = tl->drives; d && barcode[0]; d = d->next) {
		if (tl_drive_action_has(d, barcode)) {
			action = tl_action_name(d->action);
			action_drive = d->serial;
		}
		if (d->last_action && (! strcmp(d->last_tape, barcode) || ! strcmp(d->last_other, barcode)) &&
			(! last || d->last_finished.tv_sec > last->last_finished.tv_sec ||
			 (d->last_finished.tv_sec == last->last_finished.tv_sec &&
			  d->last_finished.tv_nsec > last->last_finished.tv_nsec)))
			last = d;
		if (d->checked.action && ! strcmp(d->checked.tape, barcode) &&
			(! checked || d->checked.finished.tv_sec > checked->checked.finished.tv_sec ||
			 (d->checked.finished.tv_sec == checked->checked.finished.tv_sec &&
			  d->checked.finished.tv_nsec > checked->checked.finished.tv_nsec)))
			checked = d;
	}
	tl_json_str(t, "action", action);
	tl_json_str(t, "action_drive", action_drive);
	tl_json_str(t, "last_action", last ? tl_action_name(last->last_action) : NULL);
	tl_json_str(t, "last_drive", last ? last->serial : NULL);
	if (last)
		tl_json_int(t, "last_result", last->last_result);
	else
		tl_json_null(t, "last_result");
	tl_json_time(t, "last_finished", last ? &last->last_finished : &never);
	text_checked(t, checked);
	pthread_mutex_unlock(&tl->lock);
}

/* What is worked out from more than one layer */
static void text_tape_judgments(struct tapelib *tl, struct text *t, const struct changer_tape *tape,
								const struct ltfs_condition *cond, bool unsupported)
{
	const char *reasons[4], *format;
	unsigned cart_type = 0, density = 0;

	/* The kind of the cartridge: what a drive said, and the barcode until one did */
	if (tl_tape_kind(tl, tape->barcode, &cart_type, &density)) {
		format = tl_format_of_medium(cart_type, density);
		tl_json_str(t, "format_id", format);
		tl_json_str(t, "format_id_source", format ? "drive" : NULL);
	} else {
		format = tl_format_of_barcode(tape->barcode);
		tl_json_str(t, "format_id", format);
		tl_json_str(t, "format_id_source", format ? "barcode" : NULL);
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
		tl_json_null(t, "label_mismatch");

	reasons[0] = tape->barcode[0] ? NULL : "unlabeled";
	reasons[1] = tl_is_cleaning(tape) ? "cleaning" : NULL;
	/* No drive that this mount uses can handle a cartridge of this kind */
	reasons[2] = unsupported ? "unsupported" : NULL;
	/* A request took it out of use */
	reasons[3] = tape->barcode[0] && tl_tape_is_out(tl, tape->barcode) ? "user" : NULL;
	json_names(t, "excluded_reasons", reasons, 4);
}

/*
 * @param name  the name of the cartridge in the tree: its barcode, or unlabeled<n>, which
 *              is the rank by element address at this moment and changes with the inventory
 */
static void text_tape(struct tapelib *tl, struct text *t, const char *name, const struct changer_tape *tape,
					  const struct changer_inventory *inv)
{
	char mountpoint[PATH_MAX] = "", record[2048];
	struct ltfs_condition cond;
	bool read_only = false, unsupported;
	enum volume volume;

	volume = tape->where == CHANGER_ELEMENT_DATA_TRANSFER
		? tl_volume_mode_of(tl, tape->barcode, NULL, 0, &read_only) : VOL_NONE;
	tl_tape_condition(tl, tape->barcode, volume, &cond);
	/* A cleaning cartridge is of no kind that a drive handles as a volume */
	unsupported = tape->barcode[0] && ! tl_is_cleaning(tape) && tl_tape_is_unsupported(tl, tape->barcode, NULL);

	tl_json_open(t, NULL);
	tl_json_int(t, "schema", TEXT_SCHEMA);
	json_overall(t, tl_tape_overall(tape, &cond, unsupported || (tape->barcode[0] && tl_tape_is_out(tl, tape->barcode))));
	tl_json_str(t, "name", name);
	json_bool(t, "name_is_stable", tape->barcode[0] != '\0');
	tl_json_str(t, "barcode", tape->barcode);

	tl_json_open(t, "altfs");
	/* Where the files are, while the volume is mounted */
	tl_json_str(t, "volume", tl_volume_name(volume));
	if (volume == VOL_MOUNTED)
		snprintf(mountpoint, sizeof(mountpoint), "%s/%s", tl->mountpoint ? tl->mountpoint : "", tape->barcode);
	tl_json_str(t, "mountpoint", mountpoint);
	/* Read-only on request, or because a read of the cartridge failed once */
	tl_json_str(t, "mount_mode", volume == VOL_NONE ? NULL : read_only ? "ro" : "rw");
	text_tape_action(tl, t, tape->barcode);
	text_tape_judgments(tl, t, tape, &cond, unsupported);
	text_tape_available(tl, t, tape, inv, &cond);
	tl_json_close(t);

	tl_json_open(t, "changer");
	tl_json_str(t, "where", where_name(tape->where));
	tl_json_int(t, "address", tape->address);
	tl_json_str(t, "drive", tl_drive_of(tape, inv));
	tl_json_str(t, "state", changer_tape_state_name(tape->state));
	if (tape->home)
		tl_json_int(t, "home", tape->home);
	else
		tl_json_null(t, "home");
	json_exception(t, tape->state == CHANGER_TAPE_NOT_ACCESSIBLE, tape->asc, tape->ascq);
	tl_json_str(t, "raw_volume_tag", tape->barcode[0] ? NULL : tape->raw_voltag);
	tl_json_time(t, "first_seen", &tape->first_seen);
	tl_json_time(t, "last_seen", &tape->last_seen);
	tl_json_close(t);

	/* "ltfsformat" and "media" */
	ltfs_condition_print(record, sizeof(record), &cond);
	json_sep(t);
	tl_text_add(t, "%s", record);
	tl_json_close(t);
	tl_text_add(t, "\n");
}

/*
 * Make the text of a file from one snapshot of the tables.
 * @return 0, -LTFS_NO_DENTRY when the object is gone, or another negative LTFS error code
 */
static int make_text_once(struct tapelib *tl, const struct where *w, struct text *t)
{
	struct changer_inventory inv;
	struct drive *d;
	size_t i, first_unlabeled;
	char name[32];
	bool found = false;
	long n;

	if (changer_inventory(tl->ch, &inv) < 0)
		return -LTFS_CHANGER_NO_ANSWER;
	first_unlabeled = inv.n_tapes - inv.n_unlabeled;
	tl_drives_records_read(tl);

	switch (w->node) {
		case NODE_LIBRARY_STATUS:
			text_library(tl, t, &inv);
			found = true;
			break;
		case NODE_TAPES_LIST:
			for (i = 0; i < first_unlabeled; i++)
				if (! tl_tape_is_excluded(tl, &inv.tapes[i]))
					text_tape(tl, t, inv.tapes[i].barcode, &inv.tapes[i], &inv);
			found = true;
			break;
		case NODE_EXCLUDED_TAPES_LIST:
			for (i = 0; i < first_unlabeled; i++)
				if (tl_tape_is_excluded(tl, &inv.tapes[i]))
					text_tape(tl, t, inv.tapes[i].barcode, &inv.tapes[i], &inv);
			for (i = 0; i < inv.n_unlabeled; i++) {
				snprintf(name, sizeof(name), UNLABELED "%zu", i);
				text_tape(tl, t, name, &inv.tapes[first_unlabeled + i], &inv);
			}
			found = true;
			break;
		case NODE_DRIVES_LIST:
		case NODE_EXCLUDED_DRIVES_LIST:
			/* A drive the changer cannot name (no DVCID) is in no list */
			for (i = 0; i < inv.n_drives; i++)
				if (inv.drives[i].serial[0] &&
					tl_drive_is_used(tl, inv.drives[i].serial) == (w->node == NODE_DRIVES_LIST))
					text_drive(tl, t, &inv.drives[i], &inv);
			found = true;
			break;
		case NODE_DRIVE_POINTS:
			/* Empty until a list has run on the drive */
			pthread_mutex_lock(&tl->lock);
			d = tl_drive_record(tl, w->drive, false);
			if (d && d->points)
				tl_text_add(t, "%s", d->points);
			found = d != NULL;
			pthread_mutex_unlock(&tl->lock);
			break;
		case NODE_DRIVE_STATUS:
		case NODE_EXCLUDED_DRIVE:
			for (i = 0; i < inv.n_drives && ! found; i++) {
				if (inv.drives[i].serial[0] && ! strcmp(inv.drives[i].serial, w->drive)) {
					text_drive(tl, t, &inv.drives[i], &inv);
					found = true;
				}
			}
			break;
		case NODE_EXCLUDED_TAPE:
			n = tl_unlabeled_number(w->tape);
			if (n >= 0 && (size_t) n < inv.n_unlabeled) {
				text_tape(tl, t, w->tape, &inv.tapes[first_unlabeled + n], &inv);
				found = true;
			}
			for (i = 0; n < 0 && i < first_unlabeled; i++) {
				if (! strcmp(inv.tapes[i].barcode, w->tape) && tl_tape_is_excluded(tl, &inv.tapes[i])) {
					text_tape(tl, t, w->tape, &inv.tapes[i], &inv);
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
					(w->node != NODE_TAPE || ! tl_tape_is_excluded(tl, &inv.tapes[i]))) {
					text_tape(tl, t, w->tape, &inv.tapes[i], &inv);
					found = true;
				}
			}
			break;
		default:
			break;
	}

	changer_inventory_free(&inv);

	if (! found)
		return -LTFS_NO_DENTRY;
	return t->failed ? -LTFS_NO_MEMORY : 0;
}

/*
 * A text is of one moment. It is made from the tables of the changer and from the state
 * of the operations, which are read one after the other: when an operation started or
 * ended in between, the text would say that the operation is over and show the cartridge
 * where it was before. Such a text is made again.
 */
int tl_make_text(struct tapelib *tl, const struct where *w, struct text *t)
{
	unsigned before, after, tries = 0;
	int ret;

	do {
		pthread_mutex_lock(&tl->lock);
		before = tl->action_changes;
		pthread_mutex_unlock(&tl->lock);
		t->len = 0;
		t->failed = false;
		ret = make_text_once(tl, w, t);
		pthread_mutex_lock(&tl->lock);
		after = tl->action_changes;
		pthread_mutex_unlock(&tl->lock);
	} while (before != after && ++tries < 8);
	return ret;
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
 * @return 0 or -LTFS_TAPELIB_BAD_REQUEST
 */
int tl_format_parse(const char *p, bool unformat, char *tape, size_t tape_size, struct format_opts *o)
{
	char key[32], word[16];
	bool flag, *target;
	char *end;

	memset(o, 0, sizeof(*o));
	tape[0] = '\0';
	p = request_space(p);
	if (*p++ != '{')
		return -LTFS_TAPELIB_BAD_REQUEST;
	p = request_space(p);
	while (*p != '}') {
		p = request_string(p, key, sizeof(key));
		if (! p)
			return -LTFS_TAPELIB_BAD_REQUEST;
		p = request_space(p);
		if (*p++ != ':')
			return -LTFS_TAPELIB_BAD_REQUEST;
		p = request_space(p);

		if (! strcmp(key, "tape")) {
			p = request_string(p, tape, tape_size);
		} else if (unformat) {
			/* Nothing is made, so nothing but how the old volume goes */
			target = ! strcmp(key, "long_wipe") ? &o->long_wipe
				: ! strcmp(key, "destructive") ? &o->destructive : NULL;
			if (! target)
				return -LTFS_TAPELIB_BAD_REQUEST;
			flag = ! strncmp(p, "true", 4);
			if (! flag && strncmp(p, "false", 5))
				return -LTFS_TAPELIB_BAD_REQUEST;
			*target = flag;
			p += flag ? 4 : 5;
		} else if (! strcmp(key, "volume_name")) {
			p = request_string(p, o->volume_name, sizeof(o->volume_name));
		} else if (! strcmp(key, "rules")) {
			p = request_string(p, o->rules, sizeof(o->rules));
		} else if (! strcmp(key, "density")) {
			p = request_string(p, word, sizeof(word));
			if (p && (o->density = density_of_name(word)) < 0)
				return -LTFS_TAPELIB_BAD_REQUEST;
		} else if (! strcmp(key, "blocksize")) {
			if (*p < '0' || *p > '9')
				return -LTFS_TAPELIB_BAD_REQUEST;
			o->blocksize = strtoul(p, &end, 10);
			if (! o->blocksize)
				return -LTFS_TAPELIB_BAD_REQUEST;
			p = end;
		} else {
			target = ! strcmp(key, "force") ? &o->force
				: ! strcmp(key, "no_compression") ? &o->no_compression
				: ! strcmp(key, "keep_capacity") ? &o->keep_capacity
				: ! strcmp(key, "destructive") ? &o->destructive : NULL;
			if (! target)
				return -LTFS_TAPELIB_BAD_REQUEST;
			flag = ! strncmp(p, "true", 4);
			if (! flag && strncmp(p, "false", 5))
				return -LTFS_TAPELIB_BAD_REQUEST;
			*target = flag;
			p += flag ? 4 : 5;
		}
		if (! p)
			return -LTFS_TAPELIB_BAD_REQUEST;

		p = request_space(p);
		if (*p == ',')
			p = request_space(p + 1);
		else if (*p != '}')
			return -LTFS_TAPELIB_BAD_REQUEST;
	}
	p = request_space(p + 1);
	return *p || ! tape[0] ? -LTFS_TAPELIB_BAD_REQUEST : 0;
}

/*
 * A request to check or to roll back, a JSON object as for a format:
 *     {"tape":"<BARCODE>"[,"deep_recovery":true][,"full_recovery":true]}
 *     {"tape":"<BARCODE>","generation":<n>[,"erase_history":true][,"dry_run":true]}
 * A rollback has to say the generation.
 * @return 0 or -LTFS_TAPELIB_BAD_REQUEST
 */
int tl_check_parse(const char *p, bool rollback, char *tape, size_t tape_size, struct check_opts *o)
{
	char key[32];
	bool flag, *target;
	char *end;

	memset(o, 0, sizeof(*o));
	tape[0] = '\0';
	p = request_space(p);
	if (*p++ != '{')
		return -LTFS_TAPELIB_BAD_REQUEST;
	p = request_space(p);
	while (*p != '}') {
		p = request_string(p, key, sizeof(key));
		if (! p)
			return -LTFS_TAPELIB_BAD_REQUEST;
		p = request_space(p);
		if (*p++ != ':')
			return -LTFS_TAPELIB_BAD_REQUEST;
		p = request_space(p);

		if (! strcmp(key, "tape")) {
			p = request_string(p, tape, tape_size);
			if (! p)
				return -LTFS_TAPELIB_BAD_REQUEST;
		} else if (rollback && ! strcmp(key, "generation")) {
			unsigned long generation;

			if (*p < '0' || *p > '9')
				return -LTFS_TAPELIB_BAD_REQUEST;
			generation = strtoul(p, &end, 10);
			if (! generation || generation > UINT_MAX)
				return -LTFS_TAPELIB_BAD_REQUEST;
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
				return -LTFS_TAPELIB_BAD_REQUEST;
			flag = ! strncmp(p, "true", 4);
			if (! flag && strncmp(p, "false", 5))
				return -LTFS_TAPELIB_BAD_REQUEST;
			*target = flag;
			p += flag ? 4 : 5;
		}

		p = request_space(p);
		if (*p == ',')
			p = request_space(p + 1);
		else if (*p != '}')
			return -LTFS_TAPELIB_BAD_REQUEST;
	}
	p = request_space(p + 1);
	if (*p || ! tape[0])
		return -LTFS_TAPELIB_BAD_REQUEST;
	/* A list goes nowhere: it takes no generation and none of the ways to go there */
	if (o->list)
		return o->generation || o->erase_history || o->dry_run ? -LTFS_TAPELIB_BAD_REQUEST : 0;
	return rollback && ! o->generation ? -LTFS_TAPELIB_BAD_REQUEST : 0;
}
