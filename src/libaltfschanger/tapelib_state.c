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
** FILE NAME:       tapelib_state.c
**
** DESCRIPTION:     The state of a tape library as structures: of the library, of a drive and
**                  of a cartridge. The texts of the tree are printed from them.
**
*************************************************************************************
*/

#include "libaltfschanger/tapelib_internal.h"
#include "libaltfschanger/tapelib_cond.h"
#include "libaltfschanger/tapelib_action.h"
#include "libaltfschanger/tapelib_state.h"

const char *tapelib_volume_name(enum tapelib_volume volume)
{
	switch (volume) {
		case TAPELIB_VOL_MOUNTING:   return "mounting";
		case TAPELIB_VOL_MOUNTED:    return "mounted";
		case TAPELIB_VOL_UNMOUNTING: return "unmounting";
		default:                     return "";
	}
}

const char *tapelib_action_name(enum tapelib_action action)
{
	switch (action) {
		case TAPELIB_ACTION_USE:      return "use";
		case TAPELIB_ACTION_EXCLUDE:  return "exclude";
		case TAPELIB_ACTION_MOVE:     return "move";
		case TAPELIB_ACTION_RETURN:   return "return";
		case TAPELIB_ACTION_MOUNT:    return "mount";
		case TAPELIB_ACTION_UNMOUNT:  return "unmount";
		case TAPELIB_ACTION_FORMAT:   return "format";
		case TAPELIB_ACTION_UNFORMAT: return "unformat";
		case TAPELIB_ACTION_CHECK:    return "check";
		case TAPELIB_ACTION_ROLLBACK: return "rollback";
		case TAPELIB_ACTION_LIST:     return "list";
		case TAPELIB_ACTION_EXCHANGE: return "exchange";
		case TAPELIB_ACTION_SERVE:    return "serve";
		default:                      return "";
	}
}

const char *tapelib_severity_name(int status)
{
	switch (TAPELIB_SEVERITY(status)) {
		case TAPELIB_SEV_OK:       return "OK";
		case TAPELIB_SEV_INFO:     return "INFO";
		case TAPELIB_SEV_WARNING:  return "WARNING";
		case TAPELIB_SEV_DEGRADED: return "DEGRADED";
		default:                   return "ERROR";
	}
}

const char *tapelib_library_status_name(enum tapelib_library_status status)
{
	switch (status) {
		case TAPELIB_LIBRARY_AVAILABLE: return "AVAILABLE";
		case TAPELIB_LIBRARY_STOPPING:  return "STOPPING";
		case TAPELIB_LIBRARY_STALE:     return "STALE";
		case TAPELIB_LIBRARY_NOT_READY: return "NOT_READY";
	}
	return "";
}

const char *tapelib_drive_status_name(enum tapelib_drive_status status)
{
	switch (status) {
		case TAPELIB_DRIVE_AVAILABLE:     return "AVAILABLE";
		case TAPELIB_DRIVE_EXCLUDED:      return "EXCLUDED";
		case TAPELIB_DRIVE_INACCESSIBLE:  return "INACCESSIBLE";
		case TAPELIB_DRIVE_NEED_CLEANING: return "NEED_CLEANING";
		case TAPELIB_DRIVE_OPEN_FAILED:   return "OPEN_FAILED";
		case TAPELIB_DRIVE_DEVICE_ERROR:  return "DEVICE_ERROR";
		case TAPELIB_DRIVE_STUCK:         return "STUCK";
	}
	return "";
}

const char *tapelib_tape_status_name(enum tapelib_tape_status status)
{
	switch (status) {
		case TAPELIB_TAPE_WRITABLE:          return "WRITABLE";
		case TAPELIB_TAPE_WRITE_PROTECTED:   return "WRITE_PROTECTED";
		case TAPELIB_TAPE_NOT_MOUNTED_YET:   return "NOT_MOUNTED_YET";
		case TAPELIB_TAPE_NEED_FORMAT:       return "NEED_FORMAT";
		case TAPELIB_TAPE_FULL:              return "FULL";
		case TAPELIB_TAPE_METADATA_WRITABLE: return "METADATA_WRITABLE";
		case TAPELIB_TAPE_EXCLUDED:          return "EXCLUDED";
		case TAPELIB_TAPE_INACCESSIBLE:      return "INACCESSIBLE";
		case TAPELIB_TAPE_DUPLICATED:        return "DUPLICATED";
		case TAPELIB_TAPE_READ_ERROR:        return "READ_ERROR";
		case TAPELIB_TAPE_WRITE_ERROR:       return "WRITE_ERROR";
		case TAPELIB_TAPE_WRITE_FENCED:      return "WRITE_FENCED";
		case TAPELIB_TAPE_UNDECRYPTABLE:     return "UNDECRYPTABLE";
		case TAPELIB_TAPE_NEED_HBA_CHECK:    return "NEED_HBA_CHECK";
		case TAPELIB_TAPE_NEED_RECOVERY:     return "NEED_RECOVERY";
		case TAPELIB_TAPE_MOUNT_FAILED:      return "MOUNT_FAILED";
	}
	return "";
}

/* The drive is a copy, or tl->lock is held. NULL: no check ran. */
static void checked_of(struct tapelib_checked *c, const struct drive *d)
{
	memset(c, 0, sizeof(*c));
	if (! d || ! d->checked.action)
		return;
	c->action = d->checked.action;
	strcpy(c->tape, d->checked.tape);
	snprintf(c->drive, sizeof(c->drive), "%s", d->serial);
	c->result = d->checked.code;
	c->opts = d->checked.opts;
	c->found = d->checked.result;
	c->has_point = d->checked.has_point;
	c->point_generation = d->checked.point_generation;
	c->n_points = d->checked.n_points;
	c->finished = d->checked.finished;
}

void tl_library_state(struct tapelib *tl, const struct changer_inventory *inv, struct tapelib_library_state *s)
{
	memset(s, 0, sizeof(*s));
	pthread_mutex_lock(&tl->lock);
	s->altfs.running_actions = tl->actions;
	s->altfs.volumes = tl->children;
	s->altfs.stopping = tl->stop;
	pthread_mutex_unlock(&tl->lock);
	s->altfs.can_refresh = ! s->altfs.stopping;
	s->status = tl_library_overall(tl, inv);

	s->changer.info = inv->info;
	s->changer.ready = inv->ready;
	s->changer.not_ready_reason = inv->ready ? 0
		: inv->not_ready_reason < 0 ? -inv->not_ready_reason : inv->not_ready_reason;
	s->changer.stale = inv->stale;
	s->changer.inventory_time = inv->inventory_time;
	s->changer.tapes = inv->n_tapes - inv->n_unlabeled;
	s->changer.unlabeled = inv->n_unlabeled;
	s->changer.drives = inv->n_drives;
	s->changer.storage_free = inv->storage_free;
	s->changer.storage_unusable = inv->storage_unusable;
	s->changer.ie_free = inv->ie_free;
}

/* The actions that a call would be taken for now */
static unsigned drive_available(struct tapelib *tl, const struct changer_drive *d, const struct drive *rec,
								const struct changer_inventory *inv)
{
	static const enum tapelib_action on_volume[] = {
		TAPELIB_ACTION_FORMAT, TAPELIB_ACTION_CHECK, TAPELIB_ACTION_ROLLBACK, TAPELIB_ACTION_UNFORMAT,
	};
	bool volume = d->full && d->barcode[0];
	unsigned can = 0;
	size_t i;

	if (tl_action_possible(tl, d->serial, TAPELIB_ACTION_USE, NULL))
		can |= TAPELIB_CAN(TAPELIB_ACTION_USE);
	if (tl_action_possible(tl, d->serial, TAPELIB_ACTION_EXCLUDE, NULL))
		can |= TAPELIB_CAN(TAPELIB_ACTION_EXCLUDE);
	/* It can take a cartridge */
	if (rec->used && ! d->full && tl_library_can_move(inv) == 0 &&
		tl_action_possible(tl, d->serial, TAPELIB_ACTION_MOVE, NULL))
		can |= TAPELIB_CAN(TAPELIB_ACTION_MOVE);
	/* The cartridge in it can be formatted; the state of the cartridge says whether it may */
	for (i = 0; volume && i < sizeof(on_volume) / sizeof(on_volume[0]); i++)
		if (tl_action_possible(tl, d->serial, on_volume[i], d->barcode))
			can |= TAPELIB_CAN(on_volume[i]);
	return can;
}

void tl_drive_state(struct tapelib *tl, const struct changer_drive *d, const struct changer_inventory *inv,
					struct tapelib_drive_state *s)
{
	struct drive rec;

	memset(s, 0, sizeof(*s));
	tl_drive_snapshot(tl, d->serial, &rec, s->altfs.devname, sizeof(s->altfs.devname));
	s->status = tl_drive_overall(d, &rec, inv);

	s->altfs.used = rec.used;
	/* The action that runs now, and how the one before ended */
	s->altfs.action = rec.action;
	strcpy(s->altfs.action_tape, rec.action_tape);
	s->altfs.last_action = rec.last_action;
	strcpy(s->altfs.last_tape, rec.last_tape);
	s->altfs.last_result = rec.last_action ? rec.last_result : 0;
	s->altfs.last_finished = rec.last_finished;
	/* The volume of the cartridge in the drive, and the process that serves it */
	s->altfs.volume = rec.volume;
	s->altfs.volume_pid = rec.child;
	checked_of(&s->altfs.checked, &rec);
	s->altfs.available_actions = drive_available(tl, d, &rec, inv);

	s->changer = *d;

	/* What the drive said of itself after the last action of this process on it, and what
	 * went wrong in it, here or under the process that served its volume */
	s->device.observed = rec.dev_observed;
	if (rec.dev_observed.tv_sec) {
		s->device.tape_alert = rec.dev_alert;
		s->device.cleaning_requested = (rec.dev_alert & ALERT_CLEAN) != 0;
	}
	s->device.error = rec.dev_error;
	s->device.error_time = rec.dev_error_time;
	s->device.read_errors = rec.dev_read_errors;
	s->device.last_read_error = rec.dev_last_read_error;
}

static bool later(const struct ltfs_timespec *a, const struct ltfs_timespec *b)
{
	return a->tv_sec > b->tv_sec || (a->tv_sec == b->tv_sec && a->tv_nsec > b->tv_nsec);
}

/* The action that runs on the cartridge now, and the last one that ended, with its drive */
static void tape_actions(struct tapelib *tl, const char *barcode, struct tapelib_tape_state *s)
{
	struct drive *d, *last = NULL, *checked = NULL;

	pthread_mutex_lock(&tl->lock);
	for (d = tl->drives; d && barcode[0]; d = d->next) {
		if (tl_drive_action_has(d, barcode)) {
			s->altfs.action = d->action;
			snprintf(s->altfs.action_drive, sizeof(s->altfs.action_drive), "%s", d->serial);
		}
		if (d->last_action && (! strcmp(d->last_tape, barcode) || ! strcmp(d->last_other, barcode)) &&
			(! last || later(&d->last_finished, &last->last_finished)))
			last = d;
		if (d->checked.action && ! strcmp(d->checked.tape, barcode) &&
			(! checked || later(&d->checked.finished, &checked->checked.finished)))
			checked = d;
	}
	if (last) {
		s->altfs.last_action = last->last_action;
		snprintf(s->altfs.last_drive, sizeof(s->altfs.last_drive), "%s", last->serial);
		s->altfs.last_result = last->last_result;
		s->altfs.last_finished = last->last_finished;
	}
	checked_of(&s->altfs.checked, checked);
	pthread_mutex_unlock(&tl->lock);
}

/* What is worked out from more than one layer */
static void tape_judgments(struct tapelib *tl, const struct changer_tape *tape, bool unsupported,
						   struct tapelib_tape_state *s)
{
	const struct ltfs_condition *cond = &s->condition;
	unsigned cart_type = 0, density = 0;

	/* The kind of the cartridge: what a drive said, and the barcode until one did */
	if (tl_tape_kind(tl, tape->barcode, &cart_type, &density)) {
		s->altfs.format_id = tl_format_of_medium(cart_type, density);
		s->altfs.format_id_source = s->altfs.format_id ? TAPELIB_FORMAT_ID_DRIVE : TAPELIB_FORMAT_ID_UNKNOWN;
	} else {
		s->altfs.format_id = tl_format_of_barcode(tape->barcode);
		s->altfs.format_id_source = s->altfs.format_id ? TAPELIB_FORMAT_ID_BARCODE : TAPELIB_FORMAT_ID_UNKNOWN;
	}

	/* The label of the volume is of another cartridge than the barcode says. A label
	 * carries six characters. */
	if (cond->format_observed.tv_sec && ! cond->mount_result && cond->label_barcode[0] && tape->barcode[0]) {
		s->altfs.label_known = true;
		s->altfs.label_mismatch = strncmp(cond->label_barcode, tape->barcode, 6) != 0;
	/* Before a mount has read the label: the barcode that the format left in the
	 * cartridge memory, which every load reads */
	} else if (cond->media_observed.tv_sec && cond->mam_barcode[0] && tape->barcode[0]) {
		s->altfs.label_known = true;
		s->altfs.label_mismatch = strncmp(cond->mam_barcode, tape->barcode, 6) != 0;
	}

	if (! tape->barcode[0])
		s->altfs.excluded_reasons |= TAPELIB_EXCLUDED_UNLABELED;
	if (tl_is_cleaning(tape))
		s->altfs.excluded_reasons |= TAPELIB_EXCLUDED_CLEANING;
	/* No drive that the library uses can handle a cartridge of this kind */
	if (unsupported)
		s->altfs.excluded_reasons |= TAPELIB_EXCLUDED_UNSUPPORTED;
	/* A call took it out of use */
	if (tape->barcode[0] && tl_tape_is_out(tl, tape->barcode))
		s->altfs.excluded_reasons |= TAPELIB_EXCLUDED_USER;
}

static unsigned tape_available(struct tapelib *tl, const struct changer_tape *tape,
							   const struct changer_inventory *inv, const struct ltfs_condition *cond)
{
	static const enum tapelib_action on_volume[] = {
		TAPELIB_ACTION_FORMAT, TAPELIB_ACTION_CHECK, TAPELIB_ACTION_ROLLBACK, TAPELIB_ACTION_UNFORMAT,
	};
	bool read_error = cond->media_observed.tv_sec && cond->read_errors;
	int can_move = tl_library_can_move(inv);
	bool excluded = tl_tape_is_excluded(tl, tape), by_drive = false, busy;
	const struct changer_drive *d;
	struct drive *rec;
	unsigned can = 0;
	size_t i, k;

	/* A barcode that two cartridges carry names neither of them */
	for (i = 0; i < inv->n_drives && tape->barcode[0] && tape->state != CHANGER_TAPE_DUPLICATE; i++) {
		d = &inv->drives[i];
		if (! d->serial[0] || ! tl_drive_is_used(tl, d->serial))
			continue;
		/* What is excluded goes into no drive; out of one it still does */
		if (! excluded && tl_check_into_drive(tape, d, false, can_move) == 0 &&
			tl_action_possible(tl, d->serial, TAPELIB_ACTION_MOVE, tape->barcode))
			can |= TAPELIB_CAN(TAPELIB_ACTION_MOVE);
		if (! excluded && tl_check_into_drive(tape, d, true, can_move) == 0 &&
			tl_action_possible(tl, d->serial, TAPELIB_ACTION_MOUNT, tape->barcode))
			can |= TAPELIB_CAN(TAPELIB_ACTION_MOUNT);
		/* Into the place of the cartridge that a drive holds */
		if (! excluded && can_move == 0 && d->full && d->barcode[0] &&
			tape->where == CHANGER_ELEMENT_STORAGE && tape->state == CHANGER_TAPE_AVAILABLE &&
			tl_action_possible(tl, d->serial, TAPELIB_ACTION_EXCHANGE, d->barcode))
			can |= TAPELIB_CAN(TAPELIB_ACTION_EXCHANGE);
		if (tape->where == CHANGER_ELEMENT_DATA_TRANSFER && tape->address == d->address) {
			if (tl_action_possible(tl, d->serial, TAPELIB_ACTION_UNMOUNT, tape->barcode))
				can |= TAPELIB_CAN(TAPELIB_ACTION_UNMOUNT);
			if (can_move == 0 && tl_action_possible(tl, d->serial, TAPELIB_ACTION_RETURN, tape->barcode))
				can |= TAPELIB_CAN(TAPELIB_ACTION_RETURN);
			/* Not a cartridge with a read error: it is copied away, not used again */
			for (k = 0; ! read_error && k < sizeof(on_volume) / sizeof(on_volume[0]); k++)
				if (tl_action_possible(tl, d->serial, on_volume[k], tape->barcode))
					can |= TAPELIB_CAN(on_volume[k]);
		}
	}
	/* Taken back into use: what a call left out, and what the barcode alone did */
	if (tape->barcode[0] && ! tl_is_cleaning(tape) &&
		(tl_tape_is_out(tl, tape->barcode) || (tl_tape_is_unsupported(tl, tape->barcode, &by_drive) && ! by_drive)))
		can |= TAPELIB_CAN(TAPELIB_ACTION_USE);
	/* Left out by a call: from a slot, and not under an action */
	pthread_mutex_lock(&tl->lock);
	busy = tl->stop;
	for (rec = tl->drives; rec && ! busy; rec = rec->next)
		busy = tl_drive_action_has(rec, tape->barcode);
	pthread_mutex_unlock(&tl->lock);
	if (! excluded && ! busy && tape->where != CHANGER_ELEMENT_DATA_TRANSFER &&
		tape->state != CHANGER_TAPE_DUPLICATE)
		can |= TAPELIB_CAN(TAPELIB_ACTION_EXCLUDE);
	return can;
}

void tl_tape_state(struct tapelib *tl, const struct changer_tape *tape, const struct changer_inventory *inv,
				   struct tapelib_tape_state *s)
{
	bool unsupported;

	memset(s, 0, sizeof(*s));
	s->altfs.volume = tape->where == CHANGER_ELEMENT_DATA_TRANSFER
		? tl_volume_mode_of(tl, tape->barcode, NULL, 0, &s->altfs.read_only) : TAPELIB_VOL_NONE;
	tl_tape_condition(tl, tape->barcode, s->altfs.volume, &s->condition);
	/* A cleaning cartridge is of no kind that a drive handles as a volume */
	unsupported = tape->barcode[0] && ! tl_is_cleaning(tape) && tl_tape_is_unsupported(tl, tape->barcode, NULL);
	s->status = tl_tape_overall(tape, &s->condition,
								unsupported || (tape->barcode[0] && tl_tape_is_out(tl, tape->barcode)));

	/* Where the files are, while the volume is mounted */
	if (s->altfs.volume == TAPELIB_VOL_MOUNTED)
		snprintf(s->altfs.mountpoint, sizeof(s->altfs.mountpoint), "%s/%s",
				 tl->mountpoint ? tl->mountpoint : "", tape->barcode);
	tape_actions(tl, tape->barcode, s);
	tape_judgments(tl, tape, unsupported, s);
	s->altfs.available_actions = tape_available(tl, tape, inv, &s->condition);

	s->changer = *tape;
	snprintf(s->drive, sizeof(s->drive), "%s", tl_drive_of(tape, inv));
}

int tapelib_inventory(struct tapelib *tl, struct changer_inventory *inv)
{
	return changer_inventory(tl->ch, inv) < 0 ? -LTFS_CHANGER_NO_ANSWER : 0;
}

/*
 * A state is of one moment. It is made from the tables of the changer and from the state
 * of the actions, which are read one after the other: when an action started or ended in
 * between, the state would say that the action is over and show the cartridge where it
 * was before. Such a state is made again.
 */
int tl_state_read(struct tapelib *tl, int (*fill)(struct tapelib *, const struct changer_inventory *, void *),
				  void *arg)
{
	struct changer_inventory inv;
	unsigned before, after, tries = 0;
	int ret;

	do {
		pthread_mutex_lock(&tl->lock);
		before = tl->action_changes;
		pthread_mutex_unlock(&tl->lock);
		if (changer_inventory(tl->ch, &inv) < 0)
			return -LTFS_CHANGER_NO_ANSWER;
		tl_drives_records_read(tl);
		ret = fill(tl, &inv, arg);
		changer_inventory_free(&inv);
		pthread_mutex_lock(&tl->lock);
		after = tl->action_changes;
		pthread_mutex_unlock(&tl->lock);
	} while (before != after && ++tries < 8);
	return ret;
}

struct get {
	const char *name;
	void *state;
};

static int fill_library(struct tapelib *tl, const struct changer_inventory *inv, void *arg)
{
	tl_library_state(tl, inv, ((struct get *) arg)->state);
	return 0;
}

static int fill_drive(struct tapelib *tl, const struct changer_inventory *inv, void *arg)
{
	struct get *get = arg;
	size_t i;

	for (i = 0; i < inv->n_drives; i++) {
		if (inv->drives[i].serial[0] && ! strcmp(inv->drives[i].serial, get->name)) {
			tl_drive_state(tl, &inv->drives[i], inv, get->state);
			return 0;
		}
	}
	return -LTFS_DRIVE_NOT_IN_LIBRARY;
}

static int fill_tape(struct tapelib *tl, const struct changer_inventory *inv, void *arg)
{
	struct get *get = arg;
	const struct changer_tape *found = NULL;
	size_t i;

	for (i = 0; i < inv->n_tapes - inv->n_unlabeled; i++) {
		if (strcmp(inv->tapes[i].barcode, get->name))
			continue;
		if (found)
			return -LTFS_BARCODE_AMBIGUOUS;
		found = &inv->tapes[i];
	}
	if (! found)
		return -LTFS_BARCODE_NOT_FOUND;
	tl_tape_state(tl, found, inv, get->state);
	return 0;
}

int tapelib_library_get(struct tapelib *tl, struct tapelib_library_state *state)
{
	struct get get = { NULL, state };

	return tl_state_read(tl, fill_library, &get);
}

int tapelib_drive_get(struct tapelib *tl, const char *serial, struct tapelib_drive_state *state)
{
	struct get get = { serial, state };

	return serial && serial[0] ? tl_state_read(tl, fill_drive, &get) : -LTFS_DRIVE_NOT_IN_LIBRARY;
}

int tapelib_tape_get(struct tapelib *tl, const char *barcode, struct tapelib_tape_state *state)
{
	struct get get = { barcode, state };

	return barcode && barcode[0] ? tl_state_read(tl, fill_tape, &get) : -LTFS_BARCODE_NOT_FOUND;
}

void tapelib_rollback_points_free(struct tapelib_rollback_points *points)
{
	size_t i;

	if (! points)
		return;
	for (i = 0; i < points->n_points; i++)
		free(points->points[i].commit_message);
	free(points->points);
	memset(points, 0, sizeof(*points));
}

int tapelib_drive_rollback_points(struct tapelib *tl, const char *serial, struct tapelib_rollback_points *points)
{
	struct drive *d;
	size_t i;
	int ret = 0;

	memset(points, 0, sizeof(*points));
	pthread_mutex_lock(&tl->lock);
	d = serial && serial[0] ? tl_drive_record(tl, serial, false) : NULL;
	if (! d) {
		ret = -LTFS_DRIVE_NOT_IN_LIBRARY;
	} else {
		*points = d->points;
		points->points = NULL;
		points->n_points = 0;
		if (d->points.n_points) {
			points->points = calloc(d->points.n_points, sizeof(*points->points));
			if (! points->points)
				ret = -LTFS_NO_MEMORY;
		}
		for (i = 0; ret == 0 && i < d->points.n_points; i++) {
			points->points[i] = d->points.points[i];
			points->n_points++;
			if (d->points.points[i].commit_message) {
				points->points[i].commit_message = strdup(d->points.points[i].commit_message);
				if (! points->points[i].commit_message)
					ret = -LTFS_NO_MEMORY;
			}
		}
	}
	pthread_mutex_unlock(&tl->lock);
	if (ret < 0)
		tapelib_rollback_points_free(points);
	return ret;
}
