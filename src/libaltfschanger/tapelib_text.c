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
#include "libaltfschanger/tapelib_state.h"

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

static void json_status(struct text *t, const char *name, int status)
{
	tl_json_str(t, "status", name);
	tl_json_str(t, "severity", tapelib_severity_name(status));
}

/* "available_actions": the actions that a call would be taken for now, in a fixed order */
static void json_available(struct text *t, unsigned can, const enum tapelib_action *order, size_t n, bool drive)
{
	const char *names[TAPELIB_ACTION_SERVE + 1];
	size_t i;

	for (i = 0; i < n; i++)
		names[i] = ! (can & TAPELIB_CAN(order[i])) ? NULL
			/* Of a drive: it can take a cartridge */
			: drive && order[i] == TAPELIB_ACTION_MOVE ? "load" : tapelib_action_name(order[i]);
	json_names(t, "available_actions", names, n);
}

static void text_library(struct tapelib *tl, struct text *t, const struct changer_inventory *inv)
{
	struct tapelib_library_state s;
	const char *names[1] = { REFRESH };

	tl_library_state(tl, inv, &s);
	tl_json_open(t, NULL);
	tl_json_int(t, "schema", TEXT_SCHEMA);
	json_status(t, tapelib_library_status_name(s.status), s.status);
	tl_json_str(t, "serial", s.changer.info.serial_number);

	tl_json_open(t, "altfs");
	json_bool(t, "stopping", s.altfs.stopping);
	tl_json_int(t, "running_actions", s.altfs.running_actions);
	tl_json_int(t, "volumes", s.altfs.volumes);
	json_names(t, "available_actions", names, s.altfs.can_refresh ? 1 : 0);
	tl_json_close(t);

	tl_json_open(t, "changer");
	tl_json_str(t, "vendor", s.changer.info.vendor);
	tl_json_str(t, "model", s.changer.info.model);
	tl_json_str(t, "product_rev", s.changer.info.product_rev);
	json_bool(t, "ready", s.changer.ready);
	/* An EDEV_* code */
	if (s.changer.ready)
		tl_json_null(t, "not_ready_reason");
	else
		tl_json_int(t, "not_ready_reason", s.changer.not_ready_reason);
	json_bool(t, "stale", s.changer.stale);
	tl_json_time(t, "inventory_time", &s.changer.inventory_time);
	tl_json_int(t, "tapes", s.changer.tapes);
	tl_json_int(t, "unlabeled", s.changer.unlabeled);
	tl_json_int(t, "drives", s.changer.drives);
	tl_json_int(t, "storage_free", s.changer.storage_free);
	tl_json_int(t, "storage_unusable", s.changer.storage_unusable);
	tl_json_int(t, "ie_free", s.changer.ie_free);
	tl_json_close(t);

	tl_json_close(t);
	tl_text_add(t, "\n");
}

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
 * it; null when none ran since the library was opened. What the action found is as
 * libaltfs reports it.
 */
static void text_checked(struct text *t, const struct tapelib_checked *c)
{
	const struct ltfs_check_result *r = &c->found;

	if (! c->action) {
		tl_json_null(t, "check");
		return;
	}
	tl_json_open(t, "check");
	tl_json_str(t, "action", tapelib_action_name(c->action));
	tl_json_str(t, "tape", c->tape);
	tl_json_str(t, "drive", c->drive);
	tl_json_int(t, "result", c->result);
	tl_json_str(t, "verdict", r->verdict == LTFS_CHECK_CONSISTENT ? "consistent"
			 : r->verdict == LTFS_CHECK_CORRECTED ? "corrected" : "failed");
	tl_json_str(t, "stage", check_stage_name(r->stage));
	if (c->action == TAPELIB_ACTION_LIST) {
		/* The indexes themselves are in rollback-points of the drive */
		tl_json_int(t, "points", c->n_points);
	} else if (c->action == TAPELIB_ACTION_ROLLBACK) {
		tl_json_int(t, "generation", c->opts.generation);
		json_bool(t, "erase_history", c->opts.erase_history);
		json_bool(t, "dry_run", c->opts.dry_run);
		json_bool(t, "current", r->current);
		if (c->has_point)
			tl_json_int(t, "point_generation", c->point_generation);
		else
			tl_json_null(t, "point_generation");
	} else {
		json_bool(t, "deep_recovery", c->opts.deep_recovery);
		json_bool(t, "full_recovery", c->opts.recover_blocks);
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
	tl_json_time(t, "finished", &c->finished);
	tl_json_close(t);
}

static void text_drive(struct tapelib *tl, struct text *t, const struct changer_drive *d, const struct changer_inventory *inv)
{
	static const enum tapelib_action order[] = {
		TAPELIB_ACTION_USE, TAPELIB_ACTION_EXCLUDE, TAPELIB_ACTION_MOVE, TAPELIB_ACTION_FORMAT,
		TAPELIB_ACTION_CHECK, TAPELIB_ACTION_ROLLBACK, TAPELIB_ACTION_UNFORMAT,
	};
	struct tapelib_drive_state s;
	char alert[17];

	tl_drive_state(tl, d, inv, &s);
	tl_json_open(t, NULL);
	tl_json_int(t, "schema", TEXT_SCHEMA);
	json_status(t, tapelib_drive_status_name(s.status), s.status);
	tl_json_str(t, "serial", s.changer.serial);

	tl_json_open(t, "altfs");
	json_bool(t, "used", s.altfs.used);
	tl_json_str(t, "devname", s.altfs.devname);
	/* The action that runs now, and how the one before ended (an LTFS error code, 0 is success) */
	tl_json_str(t, "action", tapelib_action_name(s.altfs.action));
	tl_json_str(t, "action_tape", s.altfs.action_tape);
	tl_json_str(t, "last_action", tapelib_action_name(s.altfs.last_action));
	tl_json_str(t, "last_tape", s.altfs.last_tape);
	if (s.altfs.last_action)
		tl_json_int(t, "last_result", s.altfs.last_result);
	else
		tl_json_null(t, "last_result");
	tl_json_time(t, "last_finished", &s.altfs.last_finished);
	/* The volume of the cartridge in the drive, and the process that serves it */
	tl_json_str(t, "volume", tapelib_volume_name(s.altfs.volume));
	if (s.altfs.volume_pid)
		tl_json_int(t, "volume_pid", s.altfs.volume_pid);
	else
		tl_json_null(t, "volume_pid");
	text_checked(t, &s.altfs.checked);
	json_available(t, s.altfs.available_actions, order, sizeof(order) / sizeof(order[0]), true);
	tl_json_close(t);

	tl_json_open(t, "changer");
	tl_json_int(t, "address", s.changer.address);
	json_bool(t, "full", s.changer.full);
	/* null with full: a cartridge without a barcode */
	tl_json_str(t, "tape", s.changer.full ? s.changer.barcode : NULL);
	json_bool(t, "accessible", s.changer.accessible);
	json_exception(t, s.changer.exception, s.changer.asc, s.changer.ascq);
	tl_json_close(t);

	tl_json_open(t, "device");
	tl_json_time(t, "observed", &s.device.observed);
	if (s.device.observed.tv_sec) {
		snprintf(alert, sizeof(alert), "%016" PRIx64, s.device.tape_alert);
		tl_json_str(t, "tape_alert", alert);
		json_bool(t, "cleaning_requested", s.device.cleaning_requested);
	} else {
		tl_json_null(t, "tape_alert");
		tl_json_null(t, "cleaning_requested");
	}
	if (s.device.error)
		tl_json_int(t, "error", s.device.error);
	else
		tl_json_null(t, "error");
	tl_json_time(t, "error_time", &s.device.error_time);
	tl_json_int(t, "read_errors", s.device.read_errors);
	tl_json_time(t, "last_read_error", &s.device.last_read_error);
	tl_json_close(t);

	tl_json_close(t);
	tl_text_add(t, "\n");
}

/*
 * @param name  the name of the cartridge in the tree: its barcode, or unlabeled<n>, which
 *              is the rank by element address at this moment and changes with the inventory
 */
static void text_tape(struct tapelib *tl, struct text *t, const char *name, const struct changer_tape *tape,
					  const struct changer_inventory *inv)
{
	static const enum tapelib_action order[] = {
		TAPELIB_ACTION_MOVE, TAPELIB_ACTION_MOUNT, TAPELIB_ACTION_UNMOUNT, TAPELIB_ACTION_RETURN,
		TAPELIB_ACTION_USE, TAPELIB_ACTION_EXCLUDE, TAPELIB_ACTION_FORMAT, TAPELIB_ACTION_EXCHANGE,
		TAPELIB_ACTION_CHECK, TAPELIB_ACTION_ROLLBACK, TAPELIB_ACTION_UNFORMAT,
	};
	struct tapelib_tape_state s;
	const char *reasons[4];
	char record[2048];

	tl_tape_state(tl, tape, inv, &s);
	tl_json_open(t, NULL);
	tl_json_int(t, "schema", TEXT_SCHEMA);
	json_status(t, tapelib_tape_status_name(s.status), s.status);
	tl_json_str(t, "name", name);
	json_bool(t, "name_is_stable", s.changer.barcode[0] != '\0');
	tl_json_str(t, "barcode", s.changer.barcode);

	tl_json_open(t, "altfs");
	tl_json_str(t, "volume", tapelib_volume_name(s.altfs.volume));
	tl_json_str(t, "mountpoint", s.altfs.mountpoint);
	/* Read-only on request, or because a read of the cartridge failed once */
	tl_json_str(t, "mount_mode", s.altfs.volume == TAPELIB_VOL_NONE ? NULL : s.altfs.read_only ? "ro" : "rw");
	tl_json_str(t, "action", tapelib_action_name(s.altfs.action));
	tl_json_str(t, "action_drive", s.altfs.action_drive);
	tl_json_str(t, "last_action", tapelib_action_name(s.altfs.last_action));
	tl_json_str(t, "last_drive", s.altfs.last_drive);
	if (s.altfs.last_action)
		tl_json_int(t, "last_result", s.altfs.last_result);
	else
		tl_json_null(t, "last_result");
	tl_json_time(t, "last_finished", &s.altfs.last_finished);
	text_checked(t, &s.altfs.checked);
	tl_json_str(t, "format_id", s.altfs.format_id);
	tl_json_str(t, "format_id_source", s.altfs.format_id_source == TAPELIB_FORMAT_ID_DRIVE ? "drive"
				: s.altfs.format_id_source == TAPELIB_FORMAT_ID_BARCODE ? "barcode" : NULL);
	if (s.altfs.label_known)
		json_bool(t, "label_mismatch", s.altfs.label_mismatch);
	else
		tl_json_null(t, "label_mismatch");
	reasons[0] = s.altfs.excluded_reasons & TAPELIB_EXCLUDED_UNLABELED ? "unlabeled" : NULL;
	reasons[1] = s.altfs.excluded_reasons & TAPELIB_EXCLUDED_CLEANING ? "cleaning" : NULL;
	reasons[2] = s.altfs.excluded_reasons & TAPELIB_EXCLUDED_UNSUPPORTED ? "unsupported" : NULL;
	reasons[3] = s.altfs.excluded_reasons & TAPELIB_EXCLUDED_USER ? "user" : NULL;
	json_names(t, "excluded_reasons", reasons, 4);
	json_available(t, s.altfs.available_actions, order, sizeof(order) / sizeof(order[0]), false);
	tl_json_close(t);

	tl_json_open(t, "changer");
	tl_json_str(t, "where", where_name(s.changer.where));
	tl_json_int(t, "address", s.changer.address);
	tl_json_str(t, "drive", s.drive);
	tl_json_str(t, "state", changer_tape_state_name(s.changer.state));
	if (s.changer.home)
		tl_json_int(t, "home", s.changer.home);
	else
		tl_json_null(t, "home");
	json_exception(t, s.changer.state == CHANGER_TAPE_NOT_ACCESSIBLE, s.changer.asc, s.changer.ascq);
	tl_json_str(t, "raw_volume_tag", s.changer.barcode[0] ? NULL : s.changer.raw_voltag);
	tl_json_time(t, "first_seen", &s.changer.first_seen);
	tl_json_time(t, "last_seen", &s.changer.last_seen);
	tl_json_close(t);

	/* "ltfsformat" and "media" */
	ltfs_condition_print(record, sizeof(record), &s.condition);
	json_sep(t);
	tl_text_add(t, "%s", record);
	tl_json_close(t);
	tl_text_add(t, "\n");
}

/* The text of rollback-points: what was asked and how it ended, then an index a line */
static void text_points(struct text *t, const struct tapelib_rollback_points *points)
{
	size_t i;

	tl_json_open(t, NULL);
	tl_json_int(t, "schema", TEXT_SCHEMA);
	tl_json_str(t, "tape", points->tape);
	tl_json_str(t, "drive", points->drive);
	tl_json_int(t, "result", points->result);
	tl_json_int(t, "points", points->n_points);
	tl_json_close(t);
	tl_text_add(t, "\n");
	for (i = 0; i < points->n_points; i++) {
		const struct tapelib_rollback_point *p = &points->points[i];
		char partition[2] = { p->partition, '\0' };

		tl_json_open(t, NULL);
		if (p->supported)
			tl_json_int(t, "generation", p->generation);
		else
			tl_json_null(t, "generation");
		tl_json_time(t, "time", &p->time);
		tl_json_str(t, "partition", partition);
		tl_json_int(t, "block", p->block);
		tl_json_str(t, "commit_message", p->commit_message);
		tl_json_close(t);
		tl_text_add(t, "\n");
	}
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
			if (d && d->points.tape[0])
				text_points(t, &d->points);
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
 * @return 0, -LTFS_TAPELIB_BAD_REQUEST, -LTFS_GEN_NEEDED without a generation or
 *         -LTFS_BAD_GENERATION for one that is not a number from 1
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

			/* Not a number, less than 1 or more than a generation can be */
			if (*p < '0' || *p > '9')
				return -LTFS_BAD_GENERATION;
			generation = strtoul(p, &end, 10);
			if (! generation || generation > UINT_MAX)
				return -LTFS_BAD_GENERATION;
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
	return rollback && ! o->generation ? -LTFS_GEN_NEEDED : 0;
}
