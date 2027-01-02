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
** FILE NAME:       tapelib_action.c
**
** DESCRIPTION:     The actions of a tape library: the move, the mount, the format and the
**                  check of a cartridge, each on a thread of its own, and the processes that
**                  serve the volumes.
**
*************************************************************************************
*/

#include "libaltfschanger/tapelib_internal.h"
#include "libaltfschanger/tapelib_cond.h"
#include "libaltfschanger/tapelib_action.h"
#include "libaltfschanger/tapelib_text.h"

static void parent_forget_volume(struct ltfs_volume *vol);
static int tape_unmount(struct tapelib *tl, struct drive *d, bool force);
static void action_done(struct tapelib *tl, struct drive *d, int ret);

int tl_copy_args(const struct fuse_args *from, struct fuse_args *to)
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
 * The caller owns the record: its action is set, or no thread runs yet.
 */
int tl_drive_open(struct tapelib *tl, struct drive *d)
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
	ret = ltfs_device_open(d->serial, tl->tape_ops, vol);
	if (ret < 0)
		goto out;

	/* Every drive gets the options that were given to the mount */
	ret = tl_copy_args(&tl->tape_args, &args);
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

	pthread_mutex_lock(&tl->lock);
	free(d->devname);
	d->devname = devname;
	d->vol = vol;
	pthread_mutex_unlock(&tl->lock);
	ltfsmsg(ACL0025I, d->serial, info.name);
	return 0;

out:
	if (vol)
		ltfs_volume_free(&vol);
	ltfsmsg(ACL0026W, d->serial, ret);
	return ret;
}

/* Release the drive and close it. The cartridge that may be in it stays there. */
int tl_drive_close(struct tapelib *tl, struct drive *d)
{
	struct ltfs_volume *vol;

	pthread_mutex_lock(&tl->lock);
	vol = d->vol;
	d->vol = NULL;
	pthread_mutex_unlock(&tl->lock);

	if (vol) {
		ltfs_device_close(vol);
		ltfs_volume_free(&vol);
		ltfsmsg(ACL0027I, d->serial);
	}
	return 0;
}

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
static int tape_load(struct tapelib *tl, struct drive *d)
{
	struct ltfs_condition cond;
	char record[PATH_MAX];
	bool recorded;
	int ret, back;

	recorded = tl_condition_path(tl, d->action_tape, record, sizeof(record));
	if (recorded) {
		ltfs_set_condition_file(record, d->vol);
		if (tl_drive_condition_path(tl, d->serial, record, sizeof(record)))
			ltfs_set_drive_condition_file(record, d->vol);
	}
	ret = ltfs_load_tape(d->vol);
	if (recorded) {
		condition_loaded(d->vol);
		parent_forget_volume(d->vol);
		/* The cartridge says in its memory under which barcode it was formatted. Another
		 * one than the changer reads is told and shown, and stops nothing: the label on
		 * the outside may have been replaced. */
		if (tl_condition_path(tl, d->action_tape, record, sizeof(record)) && ltfs_condition_read(record, &cond) == 0 &&
			cond.media_observed.tv_sec && cond.mam_barcode[0] && strncmp(cond.mam_barcode, d->action_tape, 6))
			ltfsmsg(ACL0051W, d->serial, d->action_tape, cond.mam_barcode);
	}
	if (tl_tape_judge_again(tl, d->action_tape, d->vol)) {
		ltfs_release_medium(d->vol);
		back = changer_return(tl->ch, d->serial);
		if (back < 0)
			ltfsmsg(ACL0033W, d->action_tape, d->serial, back);
		else
			ltfsmsg(ACL0032I, d->action_tape, d->serial);
		return -LTFS_UNSUPPORTED_MEDIUM;
	}
	return ret;
}

static int tape_move(struct tapelib *tl, struct drive *d)
{
	int ret;

	ret = changer_load(tl->ch, d->action_tape, d->serial);
	if (ret < 0) {
		ltfsmsg(ACL0031W, d->action_tape, d->serial, ret);
		return ret;
	}
	ltfsmsg(ACL0030I, d->action_tape, d->serial);
	return tape_load(tl, d);
}

/* Unmount the volume if there is one, unload the cartridge and move it to where it came
 * from, or to a free slot */
static int tape_return(struct tapelib *tl, struct drive *d)
{
	bool mounted;
	int ret;

	pthread_mutex_lock(&tl->lock);
	mounted = d->volume != TAPELIB_VOL_NONE;
	pthread_mutex_unlock(&tl->lock);
	if (mounted) {
		ret = tape_unmount(tl, d, false);
		if (ret < 0)
			return ret;
	}

	ret = ltfs_release_medium(d->vol);
	if (ret == 0)
		ret = changer_return(tl->ch, d->serial);
	if (ret < 0)
		ltfsmsg(ACL0033W, d->action_tape, d->serial, ret);
	else
		ltfsmsg(ACL0032I, d->action_tape, d->serial);
	return ret;
}

/* Is the volume of the cartridge served now: by the front end, or by nobody without one */
static bool is_served(struct tapelib *tl, const char *barcode)
{
	return tl->host.is_served ? tl->host.is_served(barcode, tl->host.priv) : false;
}

/* What is left of a volume that is served no more. @return false when it is still there */
static bool release_served(struct tapelib *tl, const char *barcode, bool lazy)
{
	return tl->host.release ? tl->host.release(barcode, lazy, tl->host.priv) : true;
}

/*
 * The child serves one volume in one drive. The other drives and the changer belong to
 * the parent: their descriptors go here, without a command to any device, so that the
 * parent is the one process that holds them. The lock was taken before the fork: the
 * list of the drives is whole.
 */
static void child_close_devices(struct tapelib *tl, const struct drive *mine)
{
	struct drive *d;

	for (d = tl->drives; d; d = d->next)
		if (d != mine && d->vol && d->vol->device)
			tape_device_close_raw(d->vol->device);
	changer_close_raw(tl->ch);
}

/* What the thread of the child that watches the parent needs */
struct parent_watch {
	int fd;
	char tape[CHANGER_VOLTAG_MAX + 1];
	char drive[TAPE_SERIAL_LEN_MAX + 1];
};

/*
 * In the child: wait until the parent is gone. The pipe has no writer then, and the read
 * returns the end of the file. No one can ask for the unmount any more, and the volume is
 * out of reach under a tree that answers no more: the child ends the way it is told to,
 * with the signal that the parent sends for a stop. It writes what it holds and the index.
 */
static void *parent_watch_main(void *arg)
{
	struct parent_watch *w = arg;
	char c;
	ssize_t n;

	do {
		n = read(w->fd, &c, 1);
	} while (n > 0 || (n < 0 && errno == EINTR));
	if (n == 0) {
		ltfsmsg(ACL0069W, w->tape, w->drive);
		kill(getpid(), SIGTERM);
	}
	return NULL;
}

/* The child: this thread alone, the mounted volume and the open drive */
static void child_serve(struct tapelib *tl, struct drive *d)
{
	static struct parent_watch watch;
	pthread_attr_t attr;
	pthread_t thread;
	int ret;

	child_close_devices(tl, d);
	/* The writing end is the parent's alone: with a copy here, the pipe would never end */
	if (tl->alive[1] >= 0) {
		close(tl->alive[1]);
		tl->alive[1] = -1;
	}
	if (tl->alive[0] >= 0) {
		watch.fd = tl->alive[0];
		snprintf(watch.tape, sizeof(watch.tape), "%s", d->action_tape);
		snprintf(watch.drive, sizeof(watch.drive), "%s", d->serial);
		pthread_attr_init(&attr);
		pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
		pthread_create(&thread, &attr, parent_watch_main, &watch);
		pthread_attr_destroy(&attr);
	}
	/* The drive is open in this process too: the front end has nothing to open again */
	ret = tl->host.serve(d->mount, tl->host.priv);
	fflush(NULL);
	_exit(ret ? 1 : 0);
}

/*
 * One thread per child, until the child ends. A child that ends while no operation is
 * waiting for it (it crashed, or somebody unmounted its file system) is cleaned up after
 * here: the cartridge stays in the drive, and nothing is mounted again on its own.
 */
static void *child_main(void *arg)
{
	struct tapelib *tl = ((struct drive *) arg)->tl;
	struct drive *d = arg;
	int status = 0, ret;
	bool cleanup;
	pid_t pid;

	pthread_mutex_lock(&tl->lock);
	pid = d->child;
	pthread_mutex_unlock(&tl->lock);

	while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
		;
	/* The last word of the process on the drive */
	tl_drive_record_read(tl, d->serial);

	pthread_mutex_lock(&tl->lock);
	d->child = 0;
	d->child_status = status;
	tl->children--;
	cleanup = d->volume == TAPELIB_VOL_MOUNTED && ! d->action && ! tl->stop;
	if (cleanup) {
		d->action = TAPELIB_ACTION_SERVE;
		strcpy(d->action_tape, d->vol_tape);
		tl->actions++;
		tl->action_changes++;
	}
	pthread_cond_broadcast(&tl->child_cond);
	pthread_mutex_unlock(&tl->lock);

	if (cleanup) {
		/* An unmount from outside ends the child with 0, after it wrote the index */
		ret = (WIFEXITED(status) && WEXITSTATUS(status) == 0) ? 0 : -LTFS_VOLUME_SERVER_ENDED;
		ltfsmsg(ACL0038W, (int) pid, d->action_tape, d->serial, (unsigned) status);
		/* A child that died leaves its mount behind, with no one to answer */
		if (is_served(tl, d->action_tape))
			release_served(tl, d->action_tape, true);
		pthread_mutex_lock(&tl->lock);
		d->volume = TAPELIB_VOL_NONE;
		d->vol_tape[0] = '\0';
		pthread_mutex_unlock(&tl->lock);
		action_done(tl, d, ret);
	}
	return NULL;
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

/* Is the cartridge under the operation that runs on the drive? Call with the lock held. */
bool tl_drive_action_has(const struct drive *d, const char *barcode)
{
	return d->action && barcode[0] && (! strcmp(d->action_tape, barcode) || ! strcmp(d->action_other, barcode));
}

static void volume_set(struct tapelib *tl, struct drive *d, enum tapelib_volume volume)
{
	pthread_mutex_lock(&tl->lock);
	d->volume = volume;
	if (volume == TAPELIB_VOL_NONE)
		d->vol_tape[0] = '\0';
	pthread_mutex_unlock(&tl->lock);
}

/*
 * Mount the volume: move the cartridge into the drive if it is not there, mount in this
 * process, then fork the process that serves the file system on <mountpoint>/<BARCODE>.
 */
static int tape_mount(struct tapelib *tl, struct drive *d)
{
	struct changer_drive drive;
	pthread_attr_t attr;
	pthread_t thread;
	char record[PATH_MAX];
	bool mounted = false, gone = false, read_only;
	unsigned cart_type = 0, density = 0;
	struct ltfs_condition cond;
	int ret, i;
	pid_t pid;

	ret = changer_find_drive(tl->ch, d->serial, &drive);
	if (ret == 0 && ! drive.full) {
		ret = changer_load(tl->ch, d->action_tape, d->serial);
		/* An unformatted or damaged tape still loads; what fails here is the drive */
		if (ret == 0)
			ret = tape_load(tl, d);
	}
	if (ret < 0)
		goto out;

	/* A front end that serves no volume has nothing to mount with */
	if (! tl->host.prepare || ! tl->host.serve) {
		ret = -LTFS_UNSUPPORTED;
		goto out;
	}
	/* A mount that failed leaves the volume without an index structure */
	if (! d->vol->index)
		ltfs_index_alloc(&d->vol->index, d->vol);

	/* The mount adds to what is known about the cartridge, and says how it went */
	read_only = tl->read_only;
	if (tl_condition_path(tl, d->action_tape, record, sizeof(record))) {
		/* A read of this cartridge failed once: its data is copied away, and nothing is
		 * added to it. The record stays until the cartridge leaves the library. */
		if (ltfs_condition_read(record, &cond) == 0 && cond.media_observed.tv_sec && cond.read_errors) {
			if (! read_only)
				ltfsmsg(ACL0039I, d->action_tape, cond.read_errors);
			read_only = true;
		}
		ltfs_set_condition_file(record, d->vol);
		/* What goes wrong in the drive while the volume is served reaches this process
		 * through the record of the drive */
		if (tl_drive_condition_path(tl, d->serial, record, sizeof(record)))
			ltfs_set_drive_condition_file(record, d->vol);
	}
	/* A cartridge of a kind and density that this drive reads and does not write: the
	 * volume would end up read-only in any case, and here the texts say so too */
	if (! read_only && tl_tape_kind(tl, d->action_tape, &cart_type, &density) &&
		tape_is_mountable(d->vol->device, NULL, (unsigned char) cart_type, (unsigned char) density) == MEDIUM_READONLY) {
		ltfsmsg(ACL0048I, d->serial, d->action_tape);
		read_only = true;
	}
	/* The volume structure of the drive serves one cartridge after another */
	ltfs_set_readonly_mount(read_only, d->vol);
	pthread_mutex_lock(&tl->lock);
	d->vol_read_only = read_only;
	pthread_mutex_unlock(&tl->lock);

	/* Load, wait until the drive is ready, mount: all that can fail on the tape fails here */
	ret = tl->host.prepare(d->action_tape, d->serial, d->vol, read_only, &d->mount, tl->host.priv);
	if (ret != 0) {
		if (ret > 0)
			ret = -LTFS_MOUNT_ERR;
		parent_forget_volume(d->vol);
		/* The drive has said what the cartridge is. When no drive of this mount can
		 * handle that, the cartridge is not left in one. */
		if (tl_tape_judge_again(tl, d->action_tape, d->vol)) {
			ltfs_release_medium(d->vol);
			i = changer_return(tl->ch, d->serial);
			if (i < 0)
				ltfsmsg(ACL0033W, d->action_tape, d->serial, i);
			else
				ltfsmsg(ACL0032I, d->action_tape, d->serial);
			ret = -LTFS_UNSUPPORTED_MEDIUM;
		}
		goto out;
	}
	tl_tape_judge_again(tl, d->action_tape, d->vol);

	/* The child sees the list of the drives as it is under the lock */
	pthread_mutex_lock(&tl->lock);
	pid = fork();
	if (pid < 0) {
		pthread_mutex_unlock(&tl->lock);
		ret = -LTFS_FORK_ERROR;
		parent_forget_volume(d->vol);
		goto out;
	}
	if (pid == 0) {
		pthread_mutex_unlock(&tl->lock);
		child_serve(tl, d);
	}

	d->child = pid;
	tl->children++;
	pthread_attr_init(&attr);
	pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
	ret = pthread_create(&thread, &attr, child_main, d);
	pthread_attr_destroy(&attr);
	if (ret) {
		/* No one would see the child end: stop it now */
		d->child = 0;
		tl->children--;
	}
	pthread_mutex_unlock(&tl->lock);
	parent_forget_volume(d->vol);
	if (ret) {
		kill(pid, SIGKILL);
		waitpid(pid, NULL, 0);
		ret = -LTFS_FORK_ERROR;
		goto out;
	}

	/* The mount, or the end of the child, whichever comes first */
	for (i = 0; i < MOUNT_WAIT * 50 && ! mounted && ! gone; i++) {
		pthread_mutex_lock(&tl->lock);
		gone = d->child == 0;
		pthread_mutex_unlock(&tl->lock);
		mounted = ! gone && is_served(tl, d->action_tape);
		if (! mounted && ! gone)
			usleep(20 * 1000);
	}
	if (! mounted) {
		pthread_mutex_lock(&tl->lock);
		if (d->child)
			kill(d->child, SIGKILL);
		while (d->child)
			pthread_cond_wait(&tl->child_cond, &tl->lock);
		pthread_mutex_unlock(&tl->lock);
		if (is_served(tl, d->action_tape))
			release_served(tl, d->action_tape, true);
		ret = -LTFS_MOUNT_ERR;
	}

out:
	if (ret < 0) {
		volume_set(tl, d, TAPELIB_VOL_NONE);
		ltfsmsg(ACL0035W, d->action_tape, d->serial, ret);
	} else {
		volume_set(tl, d, TAPELIB_VOL_MOUNTED);
		snprintf(record, sizeof(record), "%s/%s", tl->mountpoint ? tl->mountpoint : "", d->action_tape);
		ltfsmsg(ACL0034I, d->action_tape, record, d->serial);
	}
	return ret;
}

/*
 * Unmount the volume. A plain unmount, which the kernel refuses while a file is open or a
 * process is inside; when it goes through, the child writes the index and ends. The
 * cartridge stays in the drive.
 *
 * With force, the volume leaves the tree whatever is open, and the child is told to end,
 * as at the end of the mount: an open file would keep it. The child writes what it holds
 * and the index. The files that were open fail from then on.
 */
static int tape_unmount(struct tapelib *tl, struct drive *d, bool force)
{
	int ret = 0;

	if (force) {
		ltfsmsg(ACL0068I, d->action_tape, d->serial);
		release_served(tl, d->action_tape, true);
		pthread_mutex_lock(&tl->lock);
		if (d->child)
			kill(d->child, SIGTERM);
		while (d->child)
			pthread_cond_wait(&tl->child_cond, &tl->lock);
		/* The child ends with 0 after it wrote the index */
		if (! WIFEXITED(d->child_status) || WEXITSTATUS(d->child_status) != 0)
			ret = -LTFS_VOLUME_SERVER_ENDED;
		pthread_mutex_unlock(&tl->lock);
	} else if (is_served(tl, d->action_tape) && ! release_served(tl, d->action_tape, false)
			   && is_served(tl, d->action_tape)) {
		ret = -LTFS_VOLUME_BUSY;
	} else {
		pthread_mutex_lock(&tl->lock);
		while (d->child)
			pthread_cond_wait(&tl->child_cond, &tl->lock);
		pthread_mutex_unlock(&tl->lock);
	}

	if (ret < 0) {
		volume_set(tl, d, TAPELIB_VOL_MOUNTED);
		ltfsmsg(ACL0037W, d->action_tape, d->serial, ret);
	} else {
		volume_set(tl, d, TAPELIB_VOL_NONE);
		ltfsmsg(ACL0036I, d->action_tape, d->serial);
	}
	return ret;
}

/*
 * The cartridge in the drive goes back to where it came from, and another one takes its
 * place. The new one ends as the old one was: mounted when that was mounted, loaded and
 * no more when that was only in the drive. With a changer that exchanges, the picker
 * makes one trip.
 */
static int tape_exchange(struct tapelib *tl, struct drive *d)
{
	char old[CHANGER_VOLTAG_MAX + 1], next[CHANGER_VOLTAG_MAX + 1];
	bool mounted;
	int ret;

	pthread_mutex_lock(&tl->lock);
	mounted = d->volume != TAPELIB_VOL_NONE;
	strcpy(old, d->action_tape);
	strcpy(next, d->action_other);
	pthread_mutex_unlock(&tl->lock);

	ret = mounted ? tape_unmount(tl, d, false) : 0;
	if (ret == 0)
		ret = ltfs_release_medium(d->vol);
	if (ret == 0)
		ret = changer_swap(tl->ch, next, d->serial);
	if (ret < 0) {
		ltfsmsg(ACL0050W, next, old, d->serial, ret);
		return ret;
	}
	ltfsmsg(ACL0049I, next, old, d->serial);

	/* From here the operation is about the cartridge that came */
	pthread_mutex_lock(&tl->lock);
	strcpy(d->action_tape, next);
	strcpy(d->action_other, old);
	pthread_mutex_unlock(&tl->lock);
	ret = tape_load(tl, d);
	if (ret < 0 || ! mounted)
		return ret;

	pthread_mutex_lock(&tl->lock);
	d->volume = TAPELIB_VOL_MOUNTING;
	strcpy(d->vol_tape, next);
	pthread_mutex_unlock(&tl->lock);
	return tape_mount(tl, d);
}

/*
 * Read back the volume that a format has just written: mount it in this process, which
 * reads the labels and the index, and unmount it. No file system appears, and the
 * cartridge stays as a format leaves it, in the drive and not mounted. The record of the
 * cartridge gets what a mount finds: the volume, and the capacity that the format gave.
 */
static int volume_read_back(struct tapelib *tl, struct drive *d)
{
	struct ltfs_volume *vol = NULL;
	char record[PATH_MAX];
	int ret;

	ret = ltfs_volume_alloc("altfs", &vol);
	if (ret < 0)
		return ret;
	vol->device = d->vol->device;
	vol->kmi_handle = d->vol->kmi_handle;
	if (tl_condition_path(tl, d->action_tape, record, sizeof(record)))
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
static int volume_unformat(struct tapelib *tl, struct drive *d)
{
	const struct format_opts *o = &d->format;
	struct ltfs_volume *vol = NULL;
	char record[PATH_MAX];
	int ret;

	ltfsmsg(ACL0064I, d->action_tape, d->serial, o->long_wipe ? ", with a long erase" : "");
	ret = ltfs_volume_alloc("altfs", &vol);
	if (ret < 0)
		goto out;
	vol->device = d->vol->device;
	vol->kmi_handle = d->vol->kmi_handle;
	if (tl_condition_path(tl, d->action_tape, record, sizeof(record)))
		ltfs_set_condition_file(record, vol);
	vol->append_only_mode = false;
	vol->set_pew = false;
	ret = ltfs_setup_device(vol);
	if (ret == 0)
		ret = ltfs_unformat_tape(vol, o->long_wipe, o->destructive);
	if (ret < 0)
		goto out;

	ltfsmsg(ACL0065I, d->action_tape, d->serial);
	/* No volume is there any more, and the record says so without a mount that finds out */
	condition_formatted(vol);
	condition_mounted(-LTFS_NOT_PARTITIONED, vol);
	tl_tape_judge_again(tl, d->action_tape, d->vol);

out:
	if (ret < 0)
		ltfsmsg(ACL0066E, d->action_tape, d->serial, ret);
	if (vol) {
		ltfs_set_condition_file(NULL, vol);
		vol->device = NULL;
		vol->kmi_handle = NULL;
		ltfs_volume_free(&vol);
	}
	return ret;
}

static int volume_format(struct tapelib *tl, struct drive *d)
{
	struct ltfs_volume *vol = NULL, *probe = NULL;
	const struct format_opts *o = &d->format;
	unsigned long blocksize = LTFS_DEFAULT_BLOCKSIZE, fit;
	unsigned int max_blksize = 0;
	char record[PATH_MAX], volser[7];
	bool is_worm = false, formatted = false;
	int ret;

	ltfsmsg(ACL0045I, d->action_tape, d->serial);
	ret = ltfs_volume_alloc("altfs", &vol);
	if (ret < 0)
		goto out;
	vol->device = d->vol->device;
	vol->kmi_handle = d->vol->kmi_handle;
	if (tl_condition_path(tl, d->action_tape, record, sizeof(record)))
		ltfs_set_condition_file(record, vol);

	snprintf(volser, sizeof(volser), "%.6s", d->action_tape);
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
		ret = is_worm ? -LTFS_RULES_WORM : ltfs_override_policy(o->rules, true, vol);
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
	ltfsmsg(ACL0046I, d->action_tape, d->serial, ltfs_get_volume_uuid(vol));
	/* What was known of the volume before is void */
	condition_formatted(vol);
	/* The format can change the density, and with it the drives that handle the cartridge */
	tl_tape_judge_again(tl, d->action_tape, d->vol);
	formatted = true;

out:
	if (ret < 0)
		ltfsmsg(ACL0047E, d->action_tape, d->serial, ret);
	if (vol) {
		ltfs_set_condition_file(NULL, vol);
		vol->device = NULL;
		vol->kmi_handle = NULL;
		ltfs_volume_free(&vol);
	}
	if (formatted) {
		ret = volume_read_back(tl, d);
		if (ret < 0)
			ltfsmsg(ACL0052E, d->action_tape, d->serial, ret);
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
static int volume_check(struct tapelib *tl, struct drive *d)
{
	bool rollback = d->action == TAPELIB_ACTION_ROLLBACK, list = d->action == TAPELIB_ACTION_LIST;
	struct tapelib_rollback_points points;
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
		ltfsmsg(ACL0059I, d->action_tape, d->serial);
	else if (rollback)
		ltfsmsg(ACL0056I, d->action_tape, d->serial, opts.generation);
	else
		ltfsmsg(ACL0053I, d->action_tape, d->serial);

	ret = ltfs_volume_alloc("altfs", &vol);
	if (ret < 0)
		goto out;
	vol->device = d->vol->device;
	vol->kmi_handle = d->vol->kmi_handle;
	if (tl_condition_path(tl, d->action_tape, record, sizeof(record)))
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
		/* The list is kept for tapelib_drive_rollback_points() and for the text of
		 * rollback-points, whether it ended or not */
		struct tapelib_rollback_point *p;

		strcpy(points.tape, d->action_tape);
		strcpy(points.drive, d->serial);
		if (n_points) {
			points.points = calloc(n_points, sizeof(*points.points));
			if (! points.points && ret == 0)
				ret = -LTFS_NO_MEMORY;
		}
		for (point = result.points, p = points.points; p && point; point = point->next, p++) {
			p->supported = point->generation != (unsigned int) -1;
			p->generation = p->supported ? point->generation : 0;
			p->time = point->mod_time;
			p->partition = point->selfptr.partition;
			p->block = point->selfptr.block;
			if (point->commit_message) {
				p->commit_message = strdup(point->commit_message);
				if (! p->commit_message && ret == 0)
					ret = -LTFS_NO_MEMORY;
			}
			points.n_points++;
		}
		points.result = ret < 0 ? -ret : 0;
	}

	if (ret < 0)
		ltfsmsg(list ? ACL0061E : rollback ? ACL0058E : ACL0055E, d->action_tape, d->serial, ret);
	else if (list)
		ltfsmsg(ACL0060I, d->action_tape, d->serial, n_points);
	else if (rollback)
		ltfsmsg(ACL0057I, d->action_tape, d->serial, result.generation_after);
	else
		ltfsmsg(ACL0054I, d->action_tape, d->serial,
				result.verdict == LTFS_CHECK_CORRECTED ? "corrected" : "consistent", result.generation_after);

	pthread_mutex_lock(&tl->lock);
	d->checked.action = d->action;
	strcpy(d->checked.tape, d->action_tape);
	d->checked.code = ret < 0 ? -ret : 0;
	d->checked.opts = opts;
	d->checked.has_point = result.point != NULL;
	d->checked.point_generation = result.point ? result.point->generation : 0;
	d->checked.result = result;
	d->checked.result.point = NULL;
	d->checked.result.points = NULL;
	d->checked.n_points = n_points;
	get_current_timespec(&d->checked.finished);
	if (list) {
		tapelib_rollback_points_free(&d->points);
		points.finished = d->checked.finished;
		d->points = points;
	}
	pthread_mutex_unlock(&tl->lock);

	ltfs_check_result_free(&result);
	if (vol) {
		ltfs_set_condition_file(NULL, vol);
		vol->device = NULL;
		vol->kmi_handle = NULL;
		ltfs_volume_free(&vol);
	}
	return ret;
}

static void action_done(struct tapelib *tl, struct drive *d, int ret)
{
	pthread_mutex_lock(&tl->lock);
	if (ret == 0 && (d->action == TAPELIB_ACTION_USE || d->action == TAPELIB_ACTION_EXCLUDE)) {
		d->used = d->action == TAPELIB_ACTION_USE;
		tl_tape_judge_all(tl);
	}

	strcpy(d->last_tape, d->action_tape);
	strcpy(d->last_other, d->action_other);
	d->action_tape[0] = '\0';
	d->action_other[0] = '\0';
	d->last_action = d->action;
	d->last_result = ret < 0 ? -ret : ret;
	get_current_timespec(&d->last_finished);
	d->action = TAPELIB_ACTION_NONE;
	tl->actions--;
	tl->action_changes++;
	pthread_cond_broadcast(&tl->action_cond);
	pthread_mutex_unlock(&tl->lock);
}

static void *action_main(void *arg)
{
	struct tapelib *tl = ((struct drive *) arg)->tl;
	struct drive *d = arg;
	enum tapelib_action action = d->action;
	int ret;

	switch (d->action) {
		case TAPELIB_ACTION_USE:     ret = tl_drive_open(tl, d); break;
		case TAPELIB_ACTION_EXCLUDE: ret = tl_drive_close(tl, d); break;
		case TAPELIB_ACTION_MOVE:    ret = tape_move(tl, d); break;
		case TAPELIB_ACTION_RETURN:  ret = tape_return(tl, d); break;
		case TAPELIB_ACTION_MOUNT:   ret = tape_mount(tl, d); break;
		case TAPELIB_ACTION_UNMOUNT: ret = tape_unmount(tl, d, d->unmount_force); break;
		case TAPELIB_ACTION_FORMAT:  ret = volume_format(tl, d); break;
		case TAPELIB_ACTION_UNFORMAT: ret = volume_unformat(tl, d); break;
		case TAPELIB_ACTION_CHECK:
		case TAPELIB_ACTION_ROLLBACK:
		case TAPELIB_ACTION_LIST:     ret = volume_check(tl, d); break;
		case TAPELIB_ACTION_EXCHANGE: ret = tape_exchange(tl, d); break;
		default:          ret = -LTFS_UNSUPPORTED; break;
	}
	tl_drive_observe(tl, d, ret);
	/* What was asked for is kept, before the operation shows as ended: a drive that could
	 * not be opened is tried again by the next life of the mount. A drive that could not
	 * be closed is still in use. */
	if (action == TAPELIB_ACTION_USE || (action == TAPELIB_ACTION_EXCLUDE && ret == 0)) {
		pthread_mutex_lock(&tl->lock);
		d->decided = true;
		d->wanted = action == TAPELIB_ACTION_USE;
		pthread_mutex_unlock(&tl->lock);
		tl_decisions_save(tl);
	}
	action_done(tl, d, ret);
	/* The operation may have read the whole library again */
	tl_records_sweep(tl);
	return NULL;
}

/*
 * Can the operation start on the drive now? The same answer for the rename that asks for
 * it and for "available_actions" of the texts. Call with the lock held.
 * @param d  the record of the drive, NULL for a drive that was never touched
 * @return 0 or a negative LTFS error code
 */
static int action_check(struct tapelib *tl, const struct drive *d, enum tapelib_action action, const char *tape)
{
	const struct drive *other;

	if (tl->stop)
		return -LTFS_LIBRARY_STOPPING;
	if (d && d->action)
		return -LTFS_DRIVE_ACTION_RUNNING;
	if ((d && d->used) == (action == TAPELIB_ACTION_USE))
		return action == TAPELIB_ACTION_USE ? -LTFS_DRIVE_ALREADY_USED : -LTFS_DRIVE_NOT_USED;
	/* A drive with a volume is not given up, and a volume is mounted once */
	if (action == TAPELIB_ACTION_EXCLUDE && d->volume != TAPELIB_VOL_NONE)
		return -LTFS_DRIVE_HAS_VOLUME;
	if (action == TAPELIB_ACTION_MOUNT && d->volume != TAPELIB_VOL_NONE)
		return -LTFS_VOLUME_MOUNTED;
	/* A drive with an error of its own takes no cartridge and mounts none: what is in it
	 * can go back */
	if ((action == TAPELIB_ACTION_MOUNT || action == TAPELIB_ACTION_MOVE) && d->dev_error)
		return -LTFS_DRIVE_HAS_ERROR;
	if (action == TAPELIB_ACTION_UNMOUNT && (d->volume != TAPELIB_VOL_MOUNTED || ! tape || strcmp(d->vol_tape, tape)))
		return -LTFS_VOLUME_NOT_MOUNTED;
	if (action == TAPELIB_ACTION_MOVE && d->volume != TAPELIB_VOL_NONE)
		return -LTFS_DRIVE_HAS_VOLUME;
	/* A cartridge goes into a drive that can use it only. A library moves it into any
	 * drive, and the failure would come from the load. */
	if ((action == TAPELIB_ACTION_MOUNT || action == TAPELIB_ACTION_MOVE) && ! tl_tape_fits_drive(tl, d, tape))
		return -LTFS_DRIVE_CANNOT_USE_TAPE;
	/* A cartridge comes into the drive, as with a move; the one in it may be mounted */
	if (action == TAPELIB_ACTION_EXCHANGE && d->dev_error)
		return -LTFS_DRIVE_HAS_ERROR;
	if (action == TAPELIB_ACTION_EXCHANGE && d->volume != TAPELIB_VOL_NONE && d->volume != TAPELIB_VOL_MOUNTED)
		return -LTFS_DRIVE_HAS_VOLUME;
	/* The cartridge is in the drive and not mounted, and the drive is sound */
	if ((action == TAPELIB_ACTION_FORMAT || action == TAPELIB_ACTION_UNFORMAT || action == TAPELIB_ACTION_CHECK || action == TAPELIB_ACTION_ROLLBACK || action == TAPELIB_ACTION_LIST) && d->volume != TAPELIB_VOL_NONE)
		return -LTFS_DRIVE_HAS_VOLUME;
	if ((action == TAPELIB_ACTION_FORMAT || action == TAPELIB_ACTION_UNFORMAT || action == TAPELIB_ACTION_CHECK || action == TAPELIB_ACTION_ROLLBACK || action == TAPELIB_ACTION_LIST) && d->dev_error)
		return -LTFS_DRIVE_HAS_ERROR;
	/* A cartridge that this drive reads and does not write takes none of what writes. The
	 * backend answers from its table of drives and cartridges: no command is sent. */
	if (action == TAPELIB_ACTION_FORMAT || action == TAPELIB_ACTION_UNFORMAT || action == TAPELIB_ACTION_CHECK || action == TAPELIB_ACTION_ROLLBACK) {
		struct tape_rec *r = tape && tape[0] ? tl_tape_record(tl, tape) : NULL;

		if (r && r->cart_type && d->vol && d->vol->device &&
			tape_is_mountable(d->vol->device, NULL, (unsigned char) r->cart_type,
							  (unsigned char) r->density) == MEDIUM_READONLY)
			return -LTFS_DRIVE_READS_ONLY;
	}
	/* One operation at a time on a cartridge, too */
	for (other = tl->drives; tape && other; other = other->next)
		if (tl_drive_action_has(other, tape))
			return -LTFS_TAPE_ACTION_RUNNING;
	return 0;
}

bool tl_action_possible(struct tapelib *tl, const char *serial, enum tapelib_action action, const char *tape)
{
	bool possible;

	pthread_mutex_lock(&tl->lock);
	possible = action_check(tl, tl_drive_record(tl, serial, false), action, tape) == 0;
	pthread_mutex_unlock(&tl->lock);
	return possible;
}

/*
 * Start an operation on a drive. The checks are made here, and the caller gets their
 * result; how the operation itself ends is in the text of the drive.
 * @return 0 or a negative LTFS error code
 */
int tl_action_start(struct tapelib *tl, const char *serial, enum tapelib_action action, const char *tape)
{
	pthread_attr_t attr;
	pthread_t thread;
	struct drive *d;
	int ret;

	pthread_mutex_lock(&tl->lock);
	d = tl_drive_record(tl, serial, true);
	ret = d ? action_check(tl, d, action, tape) : -LTFS_NO_MEMORY;
	if (ret == 0) {
		snprintf(d->action_tape, sizeof(d->action_tape), "%s", tape ? tape : "");
		pthread_attr_init(&attr);
		pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
		d->action = action;
		tl->actions++;
		tl->action_changes++;
		/* <BARCODE> is in the root from now on: the mount needs the directory */
		if (action == TAPELIB_ACTION_MOUNT) {
			d->volume = TAPELIB_VOL_MOUNTING;
			strcpy(d->vol_tape, d->action_tape);
		} else if (d->volume == TAPELIB_VOL_MOUNTED && (action == TAPELIB_ACTION_UNMOUNT || action == TAPELIB_ACTION_RETURN || action == TAPELIB_ACTION_EXCHANGE)) {
			d->volume = TAPELIB_VOL_UNMOUNTING;
		}
		ret = pthread_create(&thread, &attr, action_main, d);
		pthread_attr_destroy(&attr);
		if (ret) {
			ltfsmsg(ACL0029E, tapelib_action_name(action), serial, ret);
			if (action == TAPELIB_ACTION_MOUNT) {
				d->volume = TAPELIB_VOL_NONE;
				d->vol_tape[0] = '\0';
			} else if (d->volume == TAPELIB_VOL_UNMOUNTING) {
				d->volume = TAPELIB_VOL_MOUNTED;
			}
			d->action = TAPELIB_ACTION_NONE;
			d->action_tape[0] = '\0';
			tl->actions--;
			ret = -LTFS_ACTION_NOT_STARTED;
		}
	}
	pthread_mutex_unlock(&tl->lock);
	return ret;
}

/*
 * A move or a mount of the cartridge with the drive, on a snapshot of both.
 * @param can_move  what tl_library_can_move() says
 * @return 0 or a negative LTFS error code
 */
int tl_check_into_drive(const struct changer_tape *tape, const struct changer_drive *drive,
							bool mount, int can_move)
{
	if (tape->where == CHANGER_ELEMENT_DATA_TRANSFER) {
		/* In another drive: it goes back to storage first */
		if (tape->address != drive->address)
			return -LTFS_TAPE_IN_DRIVE;
		/* In this one: there is nothing to move, and the changer is not needed */
		return mount ? 0 : -LTFS_TAPE_ALREADY_IN_DRIVE;
	}
	if (tape->state == CHANGER_TAPE_MOVING)
		return -LTFS_TAPE_MOVING;
	if (drive->full)
		return -LTFS_DRIVE_OCCUPIED;
	/* From storage only: what is in the import/export station is imported first */
	if (tape->where != CHANGER_ELEMENT_STORAGE || tape->state != CHANGER_TAPE_AVAILABLE)
		return -LTFS_TAPE_NOT_IN_STORAGE;
	return can_move;
}

/* Is the drive in the library, and one that this library uses? */
static int drive_check(struct tapelib *tl, const char *serial, struct changer_drive *drive)
{
	if (changer_find_drive(tl->ch, serial, drive) < 0)
		return -LTFS_DRIVE_NOT_IN_LIBRARY;
	return tl_drive_is_used(tl, serial) ? 0 : -LTFS_DRIVE_NOT_USED;
}

/* Is the cartridge in the drive, and the drive one that this library uses? */
static int drive_holds(struct tapelib *tl, const char *serial, const char *barcode)
{
	struct changer_drive drive;
	int ret = drive_check(tl, serial, &drive);

	if (ret < 0)
		return ret;
	return drive.full && drive.barcode[0] && ! strcmp(drive.barcode, barcode) ? 0 : -LTFS_TAPE_NOT_IN_DRIVE;
}

/* The cartridge with that barcode, when it is one that this library uses */
static int tape_check(struct tapelib *tl, const char *barcode, struct changer_tape *tape)
{
	int ret = changer_find_tape(tl->ch, barcode, tape);

	if (ret < 0)
		return ret == -LTFS_BARCODE_AMBIGUOUS ? ret : -LTFS_BARCODE_NOT_FOUND;
	return tl_tape_is_excluded(tl, tape) ? -LTFS_TAPE_EXCLUDED : 0;
}

/*
 * A request names the cartridge that it means: the one in the drive, or it is refused.
 * A cartridge with a read error is neither written nor repaired: its data is copied away
 * while it can be read, and the cartridge is not used again until it has left the library.
 * @return 0, or a negative LTFS error code
 */
static int request_check(struct tapelib *tl, const char *serial, const char *barcode)
{
	char record[PATH_MAX];
	struct ltfs_condition cond;
	int ret;

	/* An operation: checked against what the changer says now */
	tl_library_refresh(tl);
	tl_drives_records_read(tl);
	ret = drive_holds(tl, serial, barcode);
	if (ret < 0)
		return ret;
	if (tl_condition_path(tl, barcode, record, sizeof(record)) && ltfs_condition_read(record, &cond) == 0 &&
		cond.media_observed.tv_sec && cond.read_errors)
		return -LTFS_TAPE_HAS_READ_ERRORS;
	return 0;
}


/*
 * drives/<serial>/check and drives/<serial>/rollback: one write is one request. The
 * write returns when the request is accepted; "check" in the texts of the drive and of
 * the cartridge tells what the operation found.
 */
/* Start a check, a rollback or a list of the volume in a drive, with what was asked of it */
static int check_start(struct tapelib *tl, const char *serial, const char *barcode, enum tapelib_action action,
					  const struct check_opts *opts)
{
	struct drive *d;
	int ret;

	ret = request_check(tl, serial, barcode);
	if (ret < 0)
		return ret;

	pthread_mutex_lock(&tl->request_lock);
	pthread_mutex_lock(&tl->lock);
	d = tl_drive_record(tl, serial, false);
	ret = ! d ? -LTFS_DRIVE_NOT_USED : d->action ? -LTFS_DRIVE_ACTION_RUNNING : 0;
	if (ret == 0)
		d->check = *opts;
	pthread_mutex_unlock(&tl->lock);
	if (ret == 0)
		ret = tl_action_start(tl, serial, action, barcode);
	pthread_mutex_unlock(&tl->request_lock);
	return ret;
}

int tl_check_request(struct tapelib *tl, const char *serial, bool rollback, const char *text)
{
	char barcode[CHANGER_VOLTAG_MAX + 1];
	struct check_opts opts;
	int ret;

	ret = tl_check_parse(text, rollback, barcode, sizeof(barcode), &opts);
	if (ret < 0)
		return ret;
	return check_start(tl, serial, barcode, opts.list ? TAPELIB_ACTION_LIST : rollback ? TAPELIB_ACTION_ROLLBACK : TAPELIB_ACTION_CHECK,
					   &opts);
}

/* Start a format or an unformat of the cartridge in a drive, with what was asked of it */
static int format_start(struct tapelib *tl, const char *serial, const char *barcode, bool unformat,
					  const struct format_opts *opts)
{
	struct drive *d;
	int ret;

	ret = request_check(tl, serial, barcode);
	if (ret < 0)
		return ret;

	pthread_mutex_lock(&tl->request_lock);
	pthread_mutex_lock(&tl->lock);
	d = tl_drive_record(tl, serial, false);
	ret = ! d ? -LTFS_DRIVE_NOT_USED : d->action ? -LTFS_DRIVE_ACTION_RUNNING : 0;
	if (ret == 0)
		d->format = *opts;
	pthread_mutex_unlock(&tl->lock);
	if (ret == 0)
		ret = tl_action_start(tl, serial, unformat ? TAPELIB_ACTION_UNFORMAT : TAPELIB_ACTION_FORMAT, barcode);
	pthread_mutex_unlock(&tl->request_lock);
	return ret;
}

/*
 * drives/<serial>/format: one write is one request, a JSON object,
 *     {"tape":"<BARCODE>"[,"volume_name":"..."][,"force":true]...}
 * "tape" says which cartridge is meant: the one in the drive, or the request is refused.
 * The write returns when the request is accepted; the texts of the drive and of the
 * cartridge tell how the format went.
 */
int tl_format_request(struct tapelib *tl, const char *serial, bool unformat, const char *text)
{
	char barcode[CHANGER_VOLTAG_MAX + 1];
	struct format_opts opts;
	int ret;

	ret = tl_format_parse(text, unformat, barcode, sizeof(barcode), &opts);
	if (ret < 0)
		return ret;
	return format_start(tl, serial, barcode, unformat, &opts);
}

/* A move or a mount of a cartridge with a drive: the checks, on the tables as they are now */
static int into_drive(struct tapelib *tl, const char *barcode, const char *serial, enum tapelib_action action)
{
	struct changer_drive drive;
	struct changer_tape tape;
	int ret;

	ret = drive_check(tl, serial, &drive);
	if (ret == 0)
		ret = tape_check(tl, barcode, &tape);
	if (ret < 0)
		return ret;
	ret = tl_check_into_drive(&tape, &drive, action == TAPELIB_ACTION_MOUNT, tl_library_can_move_now(tl));
	if (ret < 0)
		return ret;
	return tl_action_start(tl, serial, action, barcode);
}

/* Another cartridge in the place of the one in the drive: the checks, on the tables as they are now */
static int exchange(struct tapelib *tl, const char *old, const char *next, const char *serial)
{
	struct changer_tape tape;
	struct drive *d, *other;
	int ret;

	ret = tape_check(tl, next, &tape);
	if (ret < 0)
		return ret;
	if (tape.where == CHANGER_ELEMENT_DATA_TRANSFER)
		return -LTFS_TAPE_IN_DRIVE;
	if (tape.state == CHANGER_TAPE_MOVING)
		return -LTFS_TAPE_MOVING;
	/* From storage only, as with a move */
	if (tape.where != CHANGER_ELEMENT_STORAGE || tape.state != CHANGER_TAPE_AVAILABLE)
		return -LTFS_TAPE_NOT_IN_STORAGE;
	ret = tl_library_can_move_now(tl);
	if (ret < 0)
		return ret;

	pthread_mutex_lock(&tl->request_lock);
	pthread_mutex_lock(&tl->lock);
	d = tl_drive_record(tl, serial, false);
	ret = ! d ? -LTFS_DRIVE_NOT_USED : d->action ? -LTFS_DRIVE_ACTION_RUNNING : 0;
	for (other = tl->drives; other && ret == 0; other = other->next)
		if (tl_drive_action_has(other, next))
			ret = -LTFS_TAPE_ACTION_RUNNING;
	/* The cartridge that comes in is one that the drive can use, as with a move */
	if (ret == 0 && ! tl_tape_fits_drive(tl, d, next))
		ret = -LTFS_DRIVE_CANNOT_USE_TAPE;
	if (ret == 0)
		snprintf(d->action_other, sizeof(d->action_other), "%s", next);
	pthread_mutex_unlock(&tl->lock);
	if (ret == 0) {
		ret = tl_action_start(tl, serial, TAPELIB_ACTION_EXCHANGE, old);
		if (ret < 0) {
			pthread_mutex_lock(&tl->lock);
			if (! d->action)
				d->action_other[0] = '\0';
			pthread_mutex_unlock(&tl->lock);
		}
	}
	pthread_mutex_unlock(&tl->request_lock);
	return ret;
}

/* The tables are read again before an action: what it is given is checked against what
 * the changer says now */
static void look(struct tapelib *tl)
{
	tl_library_refresh(tl);
	tl_drives_records_read(tl);
}

int tapelib_refresh(struct tapelib *tl)
{
	int ret = tl_library_refresh(tl);

	tl_drives_records_read(tl);
	return ret == 0 ? 0 : ret == -LTFS_CHANGER_NOT_READY ? ret : -LTFS_CHANGER_NO_ANSWER;
}

int tapelib_drive_use(struct tapelib *tl, const char *serial)
{
	struct changer_drive drive;

	look(tl);
	if (changer_find_drive(tl->ch, serial, &drive) < 0)
		return -LTFS_DRIVE_NOT_IN_LIBRARY;
	return tl_action_start(tl, serial, TAPELIB_ACTION_USE, NULL);
}

int tapelib_drive_exclude(struct tapelib *tl, const char *serial)
{
	struct changer_drive drive;
	int ret;

	look(tl);
	ret = drive_check(tl, serial, &drive);
	return ret < 0 ? ret : tl_action_start(tl, serial, TAPELIB_ACTION_EXCLUDE, NULL);
}

int tapelib_tape_use(struct tapelib *tl, const char *barcode)
{
	look(tl);
	return tl_tape_use(tl, barcode);
}

int tapelib_tape_exclude(struct tapelib *tl, const char *barcode)
{
	look(tl);
	return tl_tape_exclude(tl, barcode);
}

int tapelib_tape_move(struct tapelib *tl, const char *barcode, const char *serial)
{
	look(tl);
	return into_drive(tl, barcode, serial, TAPELIB_ACTION_MOVE);
}

int tapelib_tape_return(struct tapelib *tl, const char *barcode, const char *serial)
{
	int ret;

	look(tl);
	ret = drive_holds(tl, serial, barcode);
	if (ret == 0)
		ret = tl_library_can_move_now(tl);
	return ret < 0 ? ret : tl_action_start(tl, serial, TAPELIB_ACTION_RETURN, barcode);
}

int tapelib_tape_exchange(struct tapelib *tl, const char *serial, const char *barcode, const char *next)
{
	int ret;

	look(tl);
	ret = drive_holds(tl, serial, barcode);
	return ret < 0 ? ret : exchange(tl, barcode, next, serial);
}

int tapelib_volume_mount(struct tapelib *tl, const char *barcode, const char *serial)
{
	look(tl);
	return into_drive(tl, barcode, serial, TAPELIB_ACTION_MOUNT);
}

int tapelib_volume_unmount(struct tapelib *tl, const char *barcode, const char *serial, bool force)
{
	struct drive *d;
	int ret;

	look(tl);
	ret = drive_holds(tl, serial, barcode);
	if (ret < 0)
		return ret;

	pthread_mutex_lock(&tl->request_lock);
	pthread_mutex_lock(&tl->lock);
	/* A drive with an action refuses this one at the start, and keeps what it was told */
	d = tl_drive_record(tl, serial, true);
	if (d && ! d->action)
		d->unmount_force = force;
	pthread_mutex_unlock(&tl->lock);
	ret = tl_action_start(tl, serial, TAPELIB_ACTION_UNMOUNT, barcode);
	pthread_mutex_unlock(&tl->request_lock);
	return ret;
}

int tapelib_volume_format(struct tapelib *tl, const char *barcode, const char *serial,
						  const struct tapelib_format_opts *opts)
{
	struct format_opts o;

	memset(&o, 0, sizeof(o));
	if (opts) {
		if (opts->volume_name && strlen(opts->volume_name) >= sizeof(o.volume_name))
			return -LTFS_BAD_VOLNAME;
		if (opts->rules && strlen(opts->rules) >= sizeof(o.rules))
			return -LTFS_BAD_RULES;
		if (opts->density < 0)
			return -LTFS_BAD_ARG;
		if (opts->volume_name)
			strcpy(o.volume_name, opts->volume_name);
		if (opts->rules)
			strcpy(o.rules, opts->rules);
		o.blocksize = opts->blocksize;
		o.density = opts->density;
		o.force = opts->force;
		o.no_compression = opts->no_compression;
		o.keep_capacity = opts->keep_capacity;
		o.destructive = opts->destructive;
	}
	return format_start(tl, serial, barcode, false, &o);
}

int tapelib_volume_unformat(struct tapelib *tl, const char *barcode, const char *serial,
							const struct tapelib_unformat_opts *opts)
{
	struct format_opts o;

	memset(&o, 0, sizeof(o));
	if (opts) {
		o.destructive = opts->destructive;
		o.long_wipe = opts->long_wipe;
	}
	return format_start(tl, serial, barcode, true, &o);
}

int tapelib_volume_check(struct tapelib *tl, const char *barcode, const char *serial,
						 const struct tapelib_check_opts *opts)
{
	struct check_opts o;

	memset(&o, 0, sizeof(o));
	if (opts) {
		o.deep_recovery = opts->deep_recovery;
		o.full_recovery = opts->full_recovery;
	}
	return check_start(tl, serial, barcode, TAPELIB_ACTION_CHECK, &o);
}

int tapelib_volume_rollback(struct tapelib *tl, const char *barcode, const char *serial,
							const struct tapelib_rollback_opts *opts)
{
	struct check_opts o;

	if (! opts || ! opts->generation)
		return -LTFS_GEN_NEEDED;
	memset(&o, 0, sizeof(o));
	o.generation = opts->generation;
	o.erase_history = opts->erase_history;
	o.dry_run = opts->dry_run;
	return check_start(tl, serial, barcode, TAPELIB_ACTION_ROLLBACK, &o);
}

int tapelib_volume_list_rollback_points(struct tapelib *tl, const char *barcode, const char *serial)
{
	struct check_opts o;

	memset(&o, 0, sizeof(o));
	o.list = true;
	return check_start(tl, serial, barcode, TAPELIB_ACTION_LIST, &o);
}

int tapelib_drive_wait(struct tapelib *tl, const char *serial, int *result)
{
	struct drive *d;
	int ret = 0;

	pthread_mutex_lock(&tl->lock);
	d = tl_drive_record(tl, serial, false);
	if (! d) {
		ret = -LTFS_DRIVE_NOT_USED;
	} else {
		/* The record of a drive stays until the library is closed */
		while (d->action)
			pthread_cond_wait(&tl->action_cond, &tl->lock);
		if (result)
			*result = d->last_result;
	}
	pthread_mutex_unlock(&tl->lock);
	return ret;
}
