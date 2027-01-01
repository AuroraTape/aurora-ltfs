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
** FILE NAME:       tapelib.c
**
** DESCRIPTION:     A tape library: its cartridges and drives, the actions on them and the
**                  volumes of its cartridges. A front end shows it as a tree of files through
**                  the table tapelib_fsops (altfs -o devname=<medium changer> is one):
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
**                  and nothing but an explicit action moves a cartridge.
**
**                  An action is a rename. The call checks the request and returns; the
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
**                    mv drives/<serial>/<BARCODE> drives/<serial>/unmount-force  (open files
**                                                                        do not stop it)
**
**                  A mounted volume is the directory <BARCODE> in the root. The front end
**                  prepares the volume in this process (struct tapelib_host), which forks;
**                  the child serves it, the way altfs serves a single drive. What fails at
**                  the mount fails here, with its error code; the child is only told to stop.
**
**                  The file is for Linux: it finds its processes and its mounts in /proc.
**
*************************************************************************************
*/

#include "libaltfschanger/tapelib_internal.h"
#include "libaltfschanger/tapelib_cond.h"
#include "libaltfschanger/tapelib_action.h"

/* The record of a drive. Call with the lock held. */
struct drive *tl_drive_record(struct tapelib *tl, const char *serial, bool create)
{
	struct drive *d;

	for (d = tl->drives; d; d = d->next)
		if (! strcmp(d->serial, serial))
			return d;
	if (! create || strlen(serial) >= sizeof(d->serial))
		return NULL;
	d = calloc(1, sizeof(*d));
	if (! d)
		return NULL;
	strcpy(d->serial, serial);
	d->tl = tl;
	d->next = tl->drives;
	tl->drives = d;
	return d;
}

/* A copy of the record to make text from. false when the drive was never touched. */
bool tl_drive_snapshot(struct tapelib *tl, const char *serial, struct drive *out, char *devname, size_t size)
{
	struct drive *d;

	memset(out, 0, sizeof(*out));
	devname[0] = '\0';
	pthread_mutex_lock(&tl->lock);
	d = tl_drive_record(tl, serial, false);
	if (d) {
		*out = *d;
		if (d->used && d->devname)
			snprintf(devname, size, "%s", d->devname);
	}
	pthread_mutex_unlock(&tl->lock);
	out->next = NULL;
	out->devname = NULL;
	out->vol = NULL;
	memset(&out->points, 0, sizeof(out->points));
	return d != NULL;
}

/* Does this mount use the drive? */
bool tl_drive_is_used(struct tapelib *tl, const char *serial)
{
	struct drive *d;
	bool used;

	pthread_mutex_lock(&tl->lock);
	d = tl_drive_record(tl, serial, false);
	used = d && d->used;
	pthread_mutex_unlock(&tl->lock);
	return used;
}

/* The volume of a cartridge, TAPELIB_VOL_NONE when it has none. serial and read_only may be NULL. */
enum tapelib_volume tl_volume_mode_of(struct tapelib *tl, const char *barcode, char *serial, size_t size, bool *read_only)
{
	enum tapelib_volume volume = TAPELIB_VOL_NONE;
	struct drive *d;

	if (serial)
		serial[0] = '\0';
	pthread_mutex_lock(&tl->lock);
	for (d = tl->drives; d && barcode[0]; d = d->next) {
		if (d->volume != TAPELIB_VOL_NONE && ! strcmp(d->vol_tape, barcode)) {
			volume = d->volume;
			if (read_only)
				*read_only = d->vol_read_only;
			if (serial)
				snprintf(serial, size, "%s", d->serial);
			break;
		}
	}
	pthread_mutex_unlock(&tl->lock);
	return volume;
}

enum tapelib_volume tl_volume_of(struct tapelib *tl, const char *barcode, char *serial, size_t size)
{
	return tl_volume_mode_of(tl, barcode, serial, size, NULL);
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
 * Blocks are of TAPELIB_BLOCK_SIZE, the unit of the records. Free is what is left on the counted
 * cartridges, and available is what is left on those that can be written now. No file
 * spans cartridges: the sums are not the size of what can be written in one piece.
 */
int tapelib_capacity(struct tapelib *tl, uint64_t *blocks, uint64_t *free_blocks, uint64_t *writable_blocks)
{
	static uint64_t total, left, writable;
	static time_t summed;
	static unsigned summed_at;
	struct changer_inventory inv;
	unsigned changes;
	struct ltfs_condition cond;
	const struct changer_tape *tape;
	enum tapelib_volume volume;
	size_t i;
	(void) tl;

	pthread_mutex_lock(&tl->sum_lock);
	pthread_mutex_lock(&tl->lock);
	changes = tl->action_changes;
	pthread_mutex_unlock(&tl->lock);
	/* The records change where an operation ends */
	if ((changes != summed_at || time(NULL) - summed >= STATFS_AGE) && changer_inventory(tl->ch, &inv) == 0) {
		total = left = writable = 0;
		for (i = 0; i < inv.n_tapes - inv.n_unlabeled; i++) {
			tape = &inv.tapes[i];
			if (tl_tape_is_excluded(tl, tape) || tape->state == CHANGER_TAPE_DUPLICATE)
				continue;
			volume = tape->where == CHANGER_ELEMENT_DATA_TRANSFER
				? tl_volume_mode_of(tl, tape->barcode, NULL, 0, NULL) : TAPELIB_VOL_NONE;
			tl_tape_condition(tl, tape->barcode, volume, &cond);
			if (! cond.media_observed.tv_sec || ! cond.capacity_known)
				continue;
			total += cond.total_dp;
			left += cond.remaining_dp;
			if (tl_tape_overall(tape, &cond, false) == TAPELIB_TAPE_WRITABLE)
				writable += cond.remaining_dp;
		}
		changer_inventory_free(&inv);
		summed = time(NULL);
		summed_at = changes;
	}
	*blocks = total;
	*free_blocks = left;
	*writable_blocks = writable;
	pthread_mutex_unlock(&tl->sum_lock);
	return 0;
}

/*
 * Bring the tables in line with the changer before a request is checked against them.
 * This is the start of an operation and of nothing else: a read of the tree sends no
 * command and returns the tables as they were committed last, and no thread watches the
 * changer. The device keeps what was done at its panel as a unit attention for the next
 * command, so the first operation after a change finds out and reads the tables again.
 */
int tl_library_refresh(struct tapelib *tl)
{
	int ret = changer_refresh_inventory(tl->ch);

	tl_records_sweep(tl);
	return ret;
}

void tapelib_stop(struct tapelib *tl)
{
	struct drive *d;
	(void) tl;

	/* No new operation from here, and those that run are waited for */
	pthread_mutex_lock(&tl->lock);
	tl->stop = true;
	while (tl->actions)
		pthread_cond_wait(&tl->action_cond, &tl->lock);
	/*
	 * The file system of the library is gone from the tree by now, and those of the
	 * volumes went with it. Each child writes its index and ends; the signal is for one
	 * that is kept by an open file.
	 */
	for (d = tl->drives; d; d = d->next)
		if (d->child)
			kill(d->child, SIGTERM);
	while (tl->children)
		pthread_cond_wait(&tl->child_cond, &tl->lock);
	for (d = tl->drives; d; d = d->next) {
		d->volume = TAPELIB_VOL_NONE;
		d->vol_tape[0] = '\0';
	}
	pthread_mutex_unlock(&tl->lock);

	/*
	 * The cartridges go back to storage: a drive that keeps one is not cleaned by the
	 * library, and nobody is here to return it later. No operation runs any more, so the
	 * list is read without the lock. A cartridge without a barcode is left alone, and a
	 * return that fails leaves the cartridge in its drive.
	 */
	for (d = tl->drives; d; d = d->next) {
		struct changer_drive drive;
		int ret;

		if (! d->used || ! d->vol || changer_find_drive(tl->ch, d->serial, &drive) < 0 ||
			! drive.full || ! drive.barcode[0])
			continue;
		/* A changer that does not answer is not waited for at the end: the cartridge
		 * stays loaded in its drive */
		ret = tl_library_can_move_now(tl) == 0 ? 0 : -LTFS_DEVICE_UNREADY;
		if (ret == 0)
			ret = ltfs_release_medium(d->vol);
		if (ret == 0)
			ret = changer_return(tl->ch, d->serial);
		if (ret < 0)
			ltfsmsg(ACL0033W, drive.barcode, d->serial, ret);
		else
			ltfsmsg(ACL0032I, drive.barcode, d->serial);
	}
}

/* A drive that this mount uses from the start. One that cannot be opened stays out, and
 * the mount goes on without it. */
static void open_drive(struct tapelib *tl, struct drive *d)
{
	int ret;

	if (d->used)
		return;
	ret = tl_drive_open(tl, d);
	d->last_action = TAPELIB_ACTION_USE;
	d->last_result = -ret;
	get_current_timespec(&d->last_finished);
	if (ret == 0) {
		d->used = true;
		tl_drive_observe(tl, d, 0);
	}
}

/*
 * The drives this mount uses from the start: those a request put into use in an earlier
 * life of the mount, and those of -o drives=<serial>[:<serial>...] that no request took
 * out of use.
 */
static int open_drives(struct tapelib *tl, const char *list)
{
	char *copy, *save = NULL, *tok;
	struct changer_drive drive;
	struct drive *d;

	for (d = tl->drives; d; d = d->next) {
		if (! d->decided || ! d->wanted)
			continue;
		if (changer_find_drive(tl->ch, d->serial, &drive) < 0)
			ltfsmsg(ACL0028W, d->serial);
		else
			open_drive(tl, d);
	}

	if (! list || ! list[0])
		return 0;
	copy = strdup(list);
	if (! copy) {
		ltfsmsg(ALC0002E, "drives");
		return -LTFS_NO_MEMORY;
	}
	for (tok = strtok_r(copy, ":", &save); tok; tok = strtok_r(NULL, ":", &save)) {
		if (changer_find_drive(tl->ch, tok, &drive) < 0) {
			ltfsmsg(ACL0028W, tok);
			continue;
		}
		d = tl_drive_record(tl, tok, true);
		if (! d) {
			free(copy);
			ltfsmsg(ALC0002E, "drives");
			return -LTFS_NO_MEMORY;
		}
		if (d->decided && ! d->wanted)
			ltfsmsg(ACL0042I, tok);
		else
			open_drive(tl, d);
	}
	free(copy);
	return 0;
}

/*
 * What is known of a library is kept by its serial number, in two directories: state for
 * what cannot be found out again (a read error of a cartridge, an error of a drive, what
 * requests decided), and cache next to it for what can.
 */
static int make_dirs(const char *path, mode_t mode)
{
	char buf[PATH_MAX], *p;

	if ((size_t) snprintf(buf, sizeof(buf), "%s", path) >= sizeof(buf)) {
		errno = ENAMETOOLONG;
		return -1;
	}
	for (p = buf + 1; *p; p++) {
		if (*p != '/')
			continue;
		*p = '\0';
		if (mkdir(buf, mode) < 0 && errno != EEXIST)
			return -1;
		*p = '/';
	}
	return mkdir(buf, mode) < 0 && errno != EEXIST ? -1 : 0;
}

static int state_dir_make(struct tapelib *tl, const char *serial, const char *data_dir, bool index_cache)
{
	const char *base = data_dir && data_dir[0] ? data_dir : TAPELIB_DEFAULT_DATA_DIR;
	char name[64];
	size_t i;

	snprintf(name, sizeof(name), "%s", serial[0] ? serial : "unknown");
	for (i = 0; name[i]; i++)
		if (name[i] == '/' || name[i] == ' ')
			name[i] = '_';
	if (asprintf(&tl->state_dir, "%s/%s/state", base, name) < 0) {
		tl->state_dir = NULL;
		ltfsmsg(ALC0002E, "tapelib_data_dir");
		return -LTFS_NO_MEMORY;
	}
	errno = 0;
	if (make_dirs(tl->state_dir, S_IRWXU | S_IRGRP | S_IXGRP) != 0 || access(tl->state_dir, W_OK | X_OK) < 0) {
		ltfsmsg(ACL0041E, tl->state_dir, errno);
		return -LTFS_BAD_ARG;
	}

	/*
	 * The volumes of a library are mounted again and again: the copies of their indexes
	 * go to the cache directory when the front end asks for one. The library runs without
	 * the cache when the directory cannot be made.
	 */
	if (! index_cache)
		return 0;
	if (asprintf(&tl->cache_dir, "%s/%s/cache", base, name) < 0) {
		tl->cache_dir = NULL;
		return 0;
	}
	errno = 0;
	if (make_dirs(tl->cache_dir, S_IRWXU | S_IRGRP | S_IXGRP) != 0 || access(tl->cache_dir, W_OK | X_OK) < 0) {
		ltfsmsg(ACL0063W, tl->cache_dir, errno);
		free(tl->cache_dir);
		tl->cache_dir = NULL;
		return 0;
	}
	ltfsmsg(ACL0062I, tl->cache_dir);
	return 0;
}

static void close_drives(struct tapelib *tl)
{
	struct drive *d;

	while ((d = tl->drives)) {
		tl->drives = d->next;
		tl_drive_close(tl, d);
		if (d->mount && tl->host.forget)
			tl->host.forget(d->mount, tl->host.priv);
		free(d->devname);
		tapelib_rollback_points_free(&d->points);
		free(d);
	}
	while (tl->tapes_out) {
		struct tape_out *o = tl->tapes_out;

		tl->tapes_out = o->next;
		free(o);
	}
}

/**
 * Open a tape library: its medium changer and the drives it uses from the start.
 * @param handle on success, the library. tapelib_close() frees it.
 * @param opts what to open and how, see struct tapelib_opts. The backend of the changer and
 *             the one of the drives take their options out of opts->args.
 * @return 0 on success or a negative value on error, which was reported
 */
int tapelib_open(struct tapelib **handle, const struct tapelib_opts *opts)
{
	struct tapelib *tl;
	struct changer_inventory inv;
	struct changer_opts copts;
	int ret;

	*handle = NULL;
	tl = calloc(1, sizeof(*tl));
	if (! tl) {
		ltfsmsg(ALC0002E, "tapelib");
		return -LTFS_NO_MEMORY;
	}
	tl->alive[0] = tl->alive[1] = -1;
	/* Without the pipe a child does not learn that this process is gone: the mount goes on */
	if (pipe(tl->alive) == 0) {
		fcntl(tl->alive[0], F_SETFD, FD_CLOEXEC);
		fcntl(tl->alive[1], F_SETFD, FD_CLOEXEC);
	} else {
		ltfsmsg(ACL0070W, errno);
		tl->alive[0] = tl->alive[1] = -1;
	}
	pthread_mutex_init(&tl->lock, NULL);
	pthread_mutex_init(&tl->request_lock, NULL);
	pthread_mutex_init(&tl->sum_lock, NULL);
	pthread_mutex_init(&tl->sweep_lock, NULL);
	pthread_mutex_init(&tl->save_lock, NULL);
	pthread_cond_init(&tl->action_cond, NULL);
	pthread_cond_init(&tl->child_cond, NULL);

	ret = changer_load_messages(&tl->layer_messages);
	if (ret < 0) {
		ltfsmsg(ACL0021E, opts->devname, ret);
		return ret;
	}
	memset(&copts, 0, sizeof(copts));
	ret = changer_open(&tl->ch, opts->devname, opts->changer_ops, &copts);
	if (ret < 0) {
		ltfsmsg(ACL0021E, opts->devname, ret);
		goto out_messages;
	}
	tl->owner = getuid();
	tl->tape_ops = opts->tape_ops;
	tl->host = opts->host;
	tl->read_only = opts->read_only;

	/* The backend takes its own options out of the arguments */
	ret = opts->changer_ops->parse_opts(changer_backend_handle(tl->ch), opts->args);
	if (ret < 0) {
		ltfsmsg(ACL0023E, ret);
		goto out_close;
	}
	ret = changer_inventory(tl->ch, &inv);
	if (ret < 0) {
		ltfsmsg(ACL0021E, opts->devname, ret);
		goto out_close;
	}
	ltfsmsg(ACL0022I, inv.info.vendor, inv.info.model, inv.info.serial_number, inv.n_drives, inv.n_tapes);
	snprintf(tl->serial, sizeof(tl->serial), "%s", inv.info.serial_number);
	ret = state_dir_make(tl, inv.info.serial_number, opts->data_dir, opts->index_cache);
	changer_inventory_free(&inv);
	if (ret < 0)
		goto out_close;

	ret = -LTFS_NO_MEMORY;
	if (opts->mountpoint && ! (tl->mountpoint = strdup(opts->mountpoint))) {
		ltfsmsg(ALC0002E, "mountpoint");
		goto out_close;
	}
	if (tl_copy_args(opts->args, &tl->tape_args) < 0) {
		ltfsmsg(ALC0002E, "arguments");
		goto out_close;
	}
	/* Each drive reads the options of the tape backend from the copy when it is opened.
	 * Here they only leave the arguments, for the front end knows none of them. */
	ret = ltfs_parse_library_backend_opts(opts->args, tl->tape_ops);
	if (ret < 0) {
		ltfsmsg(ACL0067E);
		goto out_close;
	}

	tl_decisions_load(tl);
	ret = open_drives(tl, opts->drives);
	if (ret < 0)
		goto out_close;
	tl_records_sweep(tl);
	*handle = tl;
	return 0;

out_close:
out_messages:
	tapelib_close(tl);
	return ret;
}

/** The serial number of the library, as its medium changer reports it */
const char *tapelib_serial(const struct tapelib *tl)
{
	return tl->serial;
}

/** The directory for the index cache of the volumes, or NULL when there is none */
const char *tapelib_cache_dir(const struct tapelib *tl)
{
	return tl->cache_dir;
}

/**
 * Close a tape library: its drives and its medium changer. tapelib_stop() comes first when
 * actions or volumes may still run.
 */
void tapelib_close(struct tapelib *tl)
{
	size_t i;

	if (! tl)
		return;
	close_drives(tl);
	for (i = 0; i < TAPE_BUCKETS; i++) {
		while (tl->tapes[i]) {
			struct tape_rec *r = tl->tapes[i];

			tl->tapes[i] = r->next;
			free(r);
		}
	}
	if (tl->alive[0] >= 0)
		close(tl->alive[0]);
	if (tl->alive[1] >= 0)
		close(tl->alive[1]);
	fuse_opt_free_args(&tl->tape_args);
	free(tl->mountpoint);
	free(tl->state_dir);
	free(tl->cache_dir);
	if (tl->ch)
		changer_close(tl->ch);
	if (tl->layer_messages)
		changer_unload_messages(tl->layer_messages);
	pthread_cond_destroy(&tl->child_cond);
	pthread_cond_destroy(&tl->action_cond);
	pthread_mutex_destroy(&tl->save_lock);
	pthread_mutex_destroy(&tl->sweep_lock);
	pthread_mutex_destroy(&tl->sum_lock);
	pthread_mutex_destroy(&tl->request_lock);
	pthread_mutex_destroy(&tl->lock);
	free(tl);
}
