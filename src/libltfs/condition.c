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
** FILE NAME:       condition.c
**
** DESCRIPTION:     The condition record of a cartridge.
**
**                  A file that holds what was learned about a cartridge while it was in a
**                  drive, for whoever looks at the cartridge when it is not: the library
**                  mount shows it, and works out from it what the cartridge is good for.
**                  The record is written by the process that holds the drive, at the points
**                  where a value changes: the end of a mount and of an unmount, a write that
**                  fails, a read that ends with a medium error, a partition that fills up.
**                  A plain write or sync does not touch it, and no command goes to the
**                  drive for it in between.
**
**                  The file is one JSON object on one line with two members, named after
**                  where the values come from:
**
**                    "ltfsformat"   the LTFS format on the tape (libaltfs)
**                    "media"        the medium (tape backend)
**
**                  Every key is always there; null is a value that was not observed. The
**                  values are stored as their sources give them, without a judgment.
**
**                  The record belongs to the cartridge, not to the volume on it: what is
**                  known about the medium, the count of the read errors above all, stays
**                  when the tape is formatted again.
**
**                  A drive has a record of its own, one object "device" in a file of the
**                  same form: the error of an operation that failed because of the drive
**                  itself (sense key 4, or a drive that does not answer), and the count of
**                  the reads in it that ended with a medium error.
**
*************************************************************************************
*/

#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <inttypes.h>
#include <sys/types.h>
#include <sys/stat.h>

#include "ltfs.h"
#include "ltfs_internal.h"
#include "ltfs_error.h"
#include "ltfslogging.h"
#include "tape.h"
#include "arch/time_internal.h"
#include "condition.h"

/* Write protections that are of the medium, not of the format */
#define MEDIA_WP_BITS (VOL_PHYSICAL_WP | VOL_PERM_WP | VOL_PERS_WP)

const char *ltfs_condition_lock_name(int lock)
{
	switch (lock) {
		case UNLOCKED_MAM:   return "unlocked";
		case LOCKED_MAM:     return "locked";
		case PERMLOCKED_MAM: return "permlocked";
		case PWE_MAM:        return "pwe";
		case PWE_MAM_DP:     return "pwe_dp";
		case PWE_MAM_IP:     return "pwe_ip";
		case PWE_MAM_BOTH:   return "pwe_both";
		default:             return "unlocked";
	}
}

static int lock_of_name(const char *name)
{
	int lock;

	for (lock = UNLOCKED_MAM; lock <= PWE_MAM_BOTH; lock++)
		if (! strcmp(name, ltfs_condition_lock_name(lock)))
			return lock;
	return UNLOCKED_MAM;
}

const char *ltfs_condition_space_name(enum condition_space space)
{
	return space == CONDITION_SPACE_NONE ? "none" : space == CONDITION_SPACE_LESS ? "less" : "ok";
}

const char *ltfs_condition_write_protect_name(unsigned write_protect)
{
	if (write_protect & VOL_PERM_WP)
		return "permanent";
	if (write_protect & VOL_PERS_WP)
		return "persistent";
	if (write_protect & VOL_PHYSICAL_WP)
		return "physical";
	return "none";
}

static unsigned write_protect_of_name(const char *name)
{
	return ! strcmp(name, "permanent") ? VOL_PERM_WP : ! strcmp(name, "persistent") ? VOL_PERS_WP :
		   ! strcmp(name, "physical") ? VOL_PHYSICAL_WP : 0;
}

/*
 * Writing
 */

struct out {
	char *buf;
	size_t size, len;
	bool observed;   /* of the object that is being written: its values are null otherwise */
};

static void out_add(struct out *o, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void out_add(struct out *o, const char *fmt, ...)
{
	va_list ap;
	int n;

	va_start(ap, fmt);
	n = vsnprintf(o->len < o->size ? o->buf + o->len : NULL, o->len < o->size ? o->size - o->len : 0, fmt, ap);
	va_end(ap);
	if (n > 0)
		o->len += n;
}

static void out_key(struct out *o, const char *key)
{
	out_add(o, "%s\"%s\":", o->len && o->buf[o->len - 1] != '{' ? "," : "", key);
}

static void out_str(struct out *o, const char *key, const char *value)
{
	out_key(o, key);
	if (o->observed && value && value[0])
		out_add(o, "\"%s\"", value);   /* names, a serial and a UUID: nothing to escape */
	else
		out_add(o, "null");
}

static void out_num(struct out *o, const char *key, bool known, uint64_t value)
{
	out_key(o, key);
	if (o->observed && known)
		out_add(o, "%" PRIu64, value);
	else
		out_add(o, "null");
}

static void out_bool(struct out *o, const char *key, bool known, bool value)
{
	out_key(o, key);
	out_add(o, ! (o->observed && known) ? "null" : value ? "true" : "false");
}

static void out_time(struct out *o, const char *key, const struct ltfs_timespec *ts)
{
	char when[32] = "";
	struct tm tm;
	ltfs_time_t sec = ts->tv_sec;
	bool observed = o->observed;

	if (sec && ltfs_gmtime(&sec, &tm))
		strftime(when, sizeof(when), "%Y-%m-%dT%H:%M:%SZ", &tm);
	o->observed = true;
	out_str(o, key, when);
	o->observed = observed;
}

/**
 * The two members of the record as JSON text, without braces around them:
 * "ltfsformat":{...},"media":{...}
 * @return the length of the text, which is cut when it is not less than @size
 */
int ltfs_condition_print(char *buf, size_t size, const struct ltfs_condition *cond)
{
	struct out o = { .buf = buf, .size = size };
	char hex[20];

	out_add(&o, "\"ltfsformat\":{");
	o.observed = cond->format_observed.tv_sec != 0;
	out_time(&o, "observed", &cond->format_observed);
	out_num(&o, "mount_result", true, cond->mount_result);
	out_str(&o, "lock", cond->mount_result ? NULL : ltfs_condition_lock_name(cond->lock));
	out_str(&o, "dp_space", cond->mount_result ? NULL : ltfs_condition_space_name(cond->dp_space));
	out_str(&o, "ip_space", cond->mount_result ? NULL : ltfs_condition_space_name(cond->ip_space));
	out_num(&o, "write_failed", ! cond->mount_result, cond->write_failed);
	out_bool(&o, "in_service", true, cond->in_service);
	out_num(&o, "unmount_result", cond->unmounted, cond->unmount_result);
	out_str(&o, "label_barcode", cond->label_barcode);
	out_str(&o, "volume_uuid", cond->volume_uuid);
	out_num(&o, "generation", ! cond->mount_result, cond->generation);
	out_num(&o, "valid_blocks", ! cond->mount_result, cond->valid_blocks);
	out_add(&o, "},\"media\":{");

	o.observed = cond->media_observed.tv_sec != 0;
	out_time(&o, "observed", &cond->media_observed);
	out_num(&o, "cart_type", true, cond->cart_type);
	out_num(&o, "density", true, cond->density);
	out_bool(&o, "encrypted", cond->encrypted != 0, cond->encrypted > 0);
	out_bool(&o, "worm", true, cond->worm);
	out_str(&o, "write_protect", ltfs_condition_write_protect_name(cond->write_protect));
	out_num(&o, "total_dp", cond->capacity_known, cond->total_dp);
	out_num(&o, "remaining_dp", cond->capacity_known, cond->remaining_dp);
	out_num(&o, "total_ip", cond->capacity_known, cond->total_ip);
	out_num(&o, "remaining_ip", cond->capacity_known, cond->remaining_ip);
	snprintf(hex, sizeof(hex), "%016" PRIx64, cond->tape_alert);
	out_str(&o, "tape_alert", hex);
	out_str(&o, "mam_barcode", cond->mam_barcode);
	/* The read errors are known without a look at the medium: none were counted */
	o.observed = true;
	out_num(&o, "read_errors", true, cond->read_errors);
	out_time(&o, "last_read_error", &cond->last_read_error);
	out_add(&o, "}");

	if (size)
		buf[o.len < size ? o.len : size - 1] = '\0';
	return (int) o.len;
}

static int text_write(const char *path, const char *text)
{
	char *tmp = NULL;
	int ret = 0;
	FILE *f;

	if (asprintf(&tmp, "%s.tmp", path) < 0)
		return -LTFS_NO_MEMORY;

	/* A reader sees the record of before or the new one, never a part of it */
	f = fopen(tmp, "w");
	if (! f) {
		ret = -LTFS_CACHE_IO;
	} else {
		if (fprintf(f, "{\"schema\":%d,%s}\n", CONDITION_SCHEMA, text) < 0)
			ret = -LTFS_CACHE_IO;
		if (fclose(f) != 0)
			ret = -LTFS_CACHE_IO;
		if (ret == 0 && rename(tmp, path) != 0)
			ret = -LTFS_CACHE_IO;
		if (ret < 0)
			unlink(tmp);
	}
	free(tmp);
	return ret;
}

static int condition_write(const char *path, const struct ltfs_condition *cond)
{
	char text[2048];

	if (ltfs_condition_print(text, sizeof(text), cond) >= (int) sizeof(text))
		return -LTFS_SMALL_BUFFER;
	return text_write(path, text);
}

/**
 * Write the record of a drive.
 * @return 0 on success or a negative value on error
 */
int ltfs_drive_condition_write(const char *path, const struct ltfs_drive_condition *cond)
{
	struct out o = { .observed = true };
	char text[512];

	CHECK_ARG_NULL(path, -LTFS_NULL_ARG);
	CHECK_ARG_NULL(cond, -LTFS_NULL_ARG);

	o.buf = text;
	o.size = sizeof(text);
	out_add(&o, "\"device\":{");
	out_num(&o, "error", cond->error != 0, cond->error);
	out_time(&o, "error_time", &cond->error_time);
	out_num(&o, "read_errors", true, cond->read_errors);
	out_time(&o, "last_read_error", &cond->last_read_error);
	out_add(&o, "}");
	if (o.len >= sizeof(text))
		return -LTFS_SMALL_BUFFER;
	return text_write(path, text);
}

/*
 * Reading. The text is the one written above: objects of plain values, one level deep.
 */

/* The value of a key of the object that begins at @obj ('{'), or NULL. The members of the
 * objects inside it are not looked at. */
static const char *value_of(const char *obj, const char *key)
{
	size_t len = strlen(key);
	const char *p = obj + 1;
	bool in_string = false;
	int depth = 0;

	for (; *p && (in_string || depth > 0 || *p != '}'); p++) {
		if (*p == '"') {
			if (! in_string && depth == 0 && ! strncmp(p + 1, key, len) && p[len + 1] == '"' && p[len + 2] == ':')
				return p + len + 3;
			in_string = ! in_string;
		} else if (! in_string && *p == '{') {
			depth++;
		} else if (! in_string && *p == '}') {
			depth--;
		}
	}
	return NULL;
}

static bool get_num(const char *obj, const char *key, uint64_t *value)
{
	const char *v = value_of(obj, key);
	char *end;

	if (! v || *v < '0' || *v > '9')
		return false;
	*value = strtoull(v, &end, 10);
	return true;
}

static bool get_str(const char *obj, const char *key, char *buf, size_t size)
{
	const char *v = value_of(obj, key), *end;

	buf[0] = '\0';
	if (! v || *v != '"')
		return false;
	end = strchr(++v, '"');
	if (! end || (size_t) (end - v) >= size)
		return false;
	memcpy(buf, v, end - v);
	buf[end - v] = '\0';
	return true;
}

/* 1 true, -1 false, 0 null or absent */
static int get_bool(const char *obj, const char *key)
{
	const char *v = value_of(obj, key);

	return ! v ? 0 : ! strncmp(v, "true", 4) ? 1 : ! strncmp(v, "false", 5) ? -1 : 0;
}

static void get_time(const char *obj, const char *key, struct ltfs_timespec *ts)
{
	char when[32];
	struct tm tm;

	memset(ts, 0, sizeof(*ts));
	memset(&tm, 0, sizeof(tm));
	if (get_str(obj, key, when, sizeof(when)) &&
		sscanf(when, "%d-%d-%dT%d:%d:%dZ", &tm.tm_year, &tm.tm_mon, &tm.tm_mday,
			   &tm.tm_hour, &tm.tm_min, &tm.tm_sec) == 6) {
		tm.tm_year -= 1900;
		tm.tm_mon -= 1;
		ts->tv_sec = ltfs_timegm(&tm);
	}
}

/**
 * Read a record.
 * @param path the file
 * @param cond on return, the record; one without any observation when there is no file
 * @return 0, -LTFS_NO_DENTRY when there is no file, another negative value for a file that
 *         cannot be read as a record
 */
int ltfs_condition_read(const char *path, struct ltfs_condition *cond)
{
	char text[4096], name[32];
	const char *obj;
	uint64_t n;
	size_t len;
	FILE *f;

	CHECK_ARG_NULL(path, -LTFS_NULL_ARG);
	CHECK_ARG_NULL(cond, -LTFS_NULL_ARG);

	memset(cond, 0, sizeof(*cond));
	f = fopen(path, "r");
	if (! f)
		return errno == ENOENT ? -LTFS_NO_DENTRY : -LTFS_CACHE_IO;
	len = fread(text, 1, sizeof(text) - 1, f);
	fclose(f);
	text[len] = '\0';

	if (! get_num(text, "schema", &n) || n != CONDITION_SCHEMA)
		return -LTFS_UNSUPPORTED;

	obj = value_of(text, "ltfsformat");
	if (! obj || *obj != '{')
		return -LTFS_UNEXPECTED_VALUE;
	get_time(obj, "observed", &cond->format_observed);
	if (get_num(obj, "mount_result", &n))
		cond->mount_result = (int) n;
	if (get_str(obj, "lock", name, sizeof(name)))
		cond->lock = lock_of_name(name);
	if (get_str(obj, "dp_space", name, sizeof(name)))
		cond->dp_space = ! strcmp(name, "none") ? CONDITION_SPACE_NONE :
						 ! strcmp(name, "less") ? CONDITION_SPACE_LESS : CONDITION_SPACE_OK;
	if (get_str(obj, "ip_space", name, sizeof(name)))
		cond->ip_space = ! strcmp(name, "none") ? CONDITION_SPACE_NONE :
						 ! strcmp(name, "less") ? CONDITION_SPACE_LESS : CONDITION_SPACE_OK;
	if (get_num(obj, "write_failed", &n))
		cond->write_failed = (int) n;
	cond->in_service = get_bool(obj, "in_service") > 0;
	cond->unmounted = get_num(obj, "unmount_result", &n);
	cond->unmount_result = cond->unmounted ? (int) n : 0;
	get_str(obj, "label_barcode", cond->label_barcode, sizeof(cond->label_barcode));
	get_str(obj, "volume_uuid", cond->volume_uuid, sizeof(cond->volume_uuid));
	get_num(obj, "generation", &cond->generation);
	get_num(obj, "valid_blocks", &cond->valid_blocks);

	obj = value_of(text, "media");
	if (! obj || *obj != '{')
		return -LTFS_UNEXPECTED_VALUE;
	get_time(obj, "observed", &cond->media_observed);
	if (get_num(obj, "cart_type", &n))
		cond->cart_type = (unsigned) n;
	if (get_num(obj, "density", &n))
		cond->density = (unsigned) n;
	cond->encrypted = get_bool(obj, "encrypted");
	cond->worm = get_bool(obj, "worm") > 0;
	if (get_str(obj, "write_protect", name, sizeof(name)))
		cond->write_protect = write_protect_of_name(name);
	cond->capacity_known = get_num(obj, "total_dp", &cond->total_dp);
	get_num(obj, "remaining_dp", &cond->remaining_dp);
	get_num(obj, "total_ip", &cond->total_ip);
	get_num(obj, "remaining_ip", &cond->remaining_ip);
	if (get_str(obj, "tape_alert", name, sizeof(name)))
		cond->tape_alert = strtoull(name, NULL, 16);
	if (! get_str(obj, "mam_barcode", cond->mam_barcode, sizeof(cond->mam_barcode)))
		cond->mam_barcode[0] = '\0';
	if (get_num(obj, "read_errors", &n))
		cond->read_errors = (unsigned) n;
	get_time(obj, "last_read_error", &cond->last_read_error);

	return 0;
}

/**
 * Read the record of a drive.
 * @param cond on return, the record; an empty one when there is no file
 * @return 0, -LTFS_NO_DENTRY when there is no file, another negative value for a file that
 *         cannot be read as a record
 */
int ltfs_drive_condition_read(const char *path, struct ltfs_drive_condition *cond)
{
	char text[1024];
	const char *obj;
	uint64_t n;
	size_t len;
	FILE *f;

	CHECK_ARG_NULL(path, -LTFS_NULL_ARG);
	CHECK_ARG_NULL(cond, -LTFS_NULL_ARG);

	memset(cond, 0, sizeof(*cond));
	f = fopen(path, "r");
	if (! f)
		return errno == ENOENT ? -LTFS_NO_DENTRY : -LTFS_CACHE_IO;
	len = fread(text, 1, sizeof(text) - 1, f);
	fclose(f);
	text[len] = '\0';

	if (! get_num(text, "schema", &n) || n != CONDITION_SCHEMA)
		return -LTFS_UNSUPPORTED;
	obj = value_of(text, "device");
	if (! obj || *obj != '{')
		return -LTFS_UNEXPECTED_VALUE;
	if (get_num(obj, "error", &n))
		cond->error = (int) n;
	get_time(obj, "error_time", &cond->error_time);
	if (get_num(obj, "read_errors", &n))
		cond->read_errors = (unsigned) n;
	get_time(obj, "last_read_error", &cond->last_read_error);
	return 0;
}

/**
 * Is the error one of the drive itself: sense key 4, or a drive that does not answer?
 * @param code a positive error code
 */
bool ltfs_condition_is_device_error(int code)
{
	return IS_HARDWARE_ERROR(code) || code == EDEV_TIMEOUT || code == EDEV_CONNECTION_LOST;
}

/*
 * The holder of the drive
 */

/**
 * Name the record of the drive of the volume. What the file holds already is taken over.
 * @param path the file, or NULL to write no record from here on
 * @param vol LTFS volume
 * @return 0 on success or a negative value on error
 */
int ltfs_set_drive_condition_file(const char *path, struct ltfs_volume *vol)
{
	CHECK_ARG_NULL(vol, -LTFS_NULL_ARG);

	free(vol->drive_condition_path);
	vol->drive_condition_path = NULL;
	free(vol->drive_condition);
	vol->drive_condition = NULL;
	if (! path)
		return 0;

	vol->drive_condition_path = strdup(path);
	vol->drive_condition = calloc(1, sizeof(*vol->drive_condition));
	if (! vol->drive_condition_path || ! vol->drive_condition) {
		ltfsmsg(ALC0002E, __FUNCTION__);
		free(vol->drive_condition_path);
		vol->drive_condition_path = NULL;
		free(vol->drive_condition);
		vol->drive_condition = NULL;
		return -LTFS_NO_MEMORY;
	}
	if (ltfs_drive_condition_read(path, vol->drive_condition) < 0)
		memset(vol->drive_condition, 0, sizeof(*vol->drive_condition));
	return 0;
}

static void drive_condition_flush(struct ltfs_volume *vol)
{
	int ret = ltfs_drive_condition_write(vol->drive_condition_path, vol->drive_condition);

	if (ret < 0)
		ltfsmsg(ALB0308W, vol->drive_condition_path, ret);
}

/**
 * An operation on the drive ended. An error of the drive itself goes to the record of the
 * drive; every other result leaves it as it is.
 * @param ret the result of the operation
 */
void condition_device_error(int ret, struct ltfs_volume *vol)
{
	struct ltfs_drive_condition *d = vol->drive_condition;

	if (! d || ret >= 0 || ! ltfs_condition_is_device_error(-ret))
		return;
	d->error = -ret;
	get_current_timespec(&d->error_time);
	drive_condition_flush(vol);
}

/**
 * Name the record of the cartridge that is, or is about to be, in the drive of the volume.
 * What the file holds already is taken over: the mount that follows adds to it.
 * @param path the file, or NULL to write no record from here on
 * @param vol LTFS volume
 * @return 0 on success or a negative value on error
 */
int ltfs_set_condition_file(const char *path, struct ltfs_volume *vol)
{
	int ret;

	CHECK_ARG_NULL(vol, -LTFS_NULL_ARG);

	free(vol->condition_path);
	vol->condition_path = NULL;
	free(vol->condition);
	vol->condition = NULL;
	if (! path)
		return 0;

	vol->condition_path = strdup(path);
	vol->condition = calloc(1, sizeof(*vol->condition));
	if (! vol->condition_path || ! vol->condition) {
		ltfsmsg(ALC0002E, __FUNCTION__);
		free(vol->condition_path);
		vol->condition_path = NULL;
		free(vol->condition);
		vol->condition = NULL;
		return -LTFS_NO_MEMORY;
	}

	/* A file that cannot be read as a record is replaced by the first write */
	ret = ltfs_condition_read(path, vol->condition);
	if (ret < 0 && ret != -LTFS_NO_DENTRY)
		memset(vol->condition, 0, sizeof(*vol->condition));
	return 0;
}

static void condition_flush(struct ltfs_volume *vol)
{
	int ret = condition_write(vol->condition_path, vol->condition);

	if (ret < 0)
		ltfsmsg(ALB0308W, vol->condition_path, ret);
}

static enum condition_space space_of(char partition, struct ltfs_volume *vol)
{
	int ro = ltfs_get_partition_readonly(partition, vol);

	return ro == -LTFS_NO_SPACE ? CONDITION_SPACE_NONE : ro == -LTFS_LESS_SPACE ? CONDITION_SPACE_LESS :
		   CONDITION_SPACE_OK;
}

/* What the tape backend says about the medium. The drive answers these from what it has
 * read at the load; the capacity is the one command that goes to the medium's log. */
/*
 * The barcode that the cartridge memory carries: the one the volume was formatted with.
 * A cartridge that was never formatted has none, and a value that is no barcode counts as
 * none. Read after every load, so that who shows the cartridge can tell before a mount
 * whether it is the one its label on the outside says.
 */
static void mam_barcode_observe(struct ltfs_volume *vol, struct ltfs_condition *c)
{
	struct tape_attr attr;
	size_t i, len;

	c->mam_barcode[0] = '\0';
	memset(&attr, 0, sizeof(attr));
	if (tape_get_attribute_from_cm(vol->device, &attr, TC_MAM_BARCODE) < 0)
		return;
	len = strnlen(attr.barcode, TC_MAM_BARCODE_SIZE);
	while (len && attr.barcode[len - 1] == ' ')
		len--;
	for (i = 0; i < len; i++)
		if (! isalnum((unsigned char) attr.barcode[i]))
			return;
	memcpy(c->mam_barcode, attr.barcode, len);
	c->mam_barcode[len] = '\0';
}

static void media_observe(struct ltfs_volume *vol, bool labeled)
{
	struct ltfs_condition *c = vol->condition;
	struct tc_drive_param param;
	struct tc_remaining_cap cap;
	uint64_t alert = 0;
	bool worm = false, ip_is_p1;

	memset(&param, 0, sizeof(param));
	if (tape_get_params(vol->device, &param) < 0)
		return;
	c->cart_type = param.cart_type;
	c->density = param.density;
	/* Known once a block of the tape was read */
	c->encrypted = vol->device->is_encrypted;
	c->write_protect = param.write_protect & MEDIA_WP_BITS;
	if (tape_get_worm_status(vol->device, &worm) == 0)
		c->worm = worm;
	if (tape_get_tape_alert(vol->device, &alert) == 0)
		c->tape_alert |= alert;
	mam_barcode_observe(vol, c);
	/* Which partition is which is in the label, and that is read at the mount */
	if (labeled && vol->label && vol->label->part_num2id[1] && tape_get_capacity(vol->device, &cap) == 0) {
		ip_is_p1 = (vol->label->part_num2id[1] == vol->label->partid_ip);
		c->total_dp = ip_is_p1 ? cap.max_p0 : cap.max_p1;
		c->remaining_dp = ip_is_p1 ? cap.remaining_p0 : cap.remaining_p1;
		c->total_ip = ip_is_p1 ? cap.max_p1 : cap.max_p0;
		c->remaining_ip = ip_is_p1 ? cap.remaining_p1 : cap.remaining_p0;
		c->capacity_known = true;
	}
	get_current_timespec(&c->media_observed);
}

/* What libaltfs knows about the mounted volume */
static void format_observe(struct ltfs_volume *vol)
{
	struct ltfs_condition *c = vol->condition;
	int lock = UNLOCKED_MAM;

	if (tape_get_cart_volume_lock_status(vol->device, &lock) == 0)
		c->lock = lock;
	c->dp_space = space_of(ltfs_dp_id(vol), vol);
	c->ip_space = space_of(ltfs_ip_id(vol), vol);
	if (vol->index) {
		c->generation = vol->index->generation;
		c->valid_blocks = vol->index->valid_blocks;
	}
	get_current_timespec(&c->format_observed);
}

/**
 * The drive has loaded the cartridge, or has tried to: what it says of the medium is
 * recorded. What is known about the format on it stays as it was.
 */
/*
 * The cartridge was formatted: what was known of its volume was of the volume before, and
 * the next mount is the first look at the new one. What is known of the cartridge stays.
 */
void condition_formatted(struct ltfs_volume *vol)
{
	struct ltfs_condition *c = vol->condition;

	if (! c)
		return;
	memset(&c->format_observed, 0, sizeof(c->format_observed));
	c->in_service = false;
	/* The capacity is of the format, and a format can change it (another density, the
	 * capacity reset): not known again until the next mount */
	c->capacity_known = false;
	c->total_dp = c->remaining_dp = c->total_ip = c->remaining_ip = 0;
	media_observe(vol, false);
	condition_flush(vol);
}

void condition_loaded(struct ltfs_volume *vol)
{
	if (! vol->condition)
		return;
	media_observe(vol, false);
	condition_flush(vol);
}

/**
 * ltfs_mount() ended.
 */
void condition_mounted(int ret, struct ltfs_volume *vol)
{
	struct ltfs_condition *c = vol->condition;
	struct ltfs_condition was;

	condition_device_error(ret, vol);
	if (! c)
		return;

	/* The format is described anew; what is known about the medium goes on */
	was = *c;
	memset(c, 0, sizeof(*c));
	c->media_observed = was.media_observed;
	c->cart_type = was.cart_type;
	c->density = was.density;
	c->encrypted = was.encrypted;
	c->worm = was.worm;
	c->write_protect = was.write_protect;
	c->capacity_known = was.capacity_known;
	c->total_dp = was.total_dp;
	c->remaining_dp = was.remaining_dp;
	c->total_ip = was.total_ip;
	c->remaining_ip = was.remaining_ip;
	c->tape_alert = was.tape_alert;
	memcpy(c->mam_barcode, was.mam_barcode, sizeof(c->mam_barcode));
	c->read_errors = was.read_errors;
	c->last_read_error = was.last_read_error;

	c->mount_result = ret < 0 ? -ret : 0;
	c->in_service = (ret == 0);
	if (vol->label) {
		snprintf(c->label_barcode, sizeof(c->label_barcode), "%s", vol->label->barcode);
		snprintf(c->volume_uuid, sizeof(c->volume_uuid), "%s", vol->label->vol_uuid);
		if (c->label_barcode[0] == ' ')
			c->label_barcode[0] = '\0';
	}
	if (ret == 0)
		format_observe(vol);
	else
		get_current_timespec(&c->format_observed);
	media_observe(vol, true);
	condition_flush(vol);
}

/**
 * ltfs_unmount() ended, with or without the index on the tape.
 */
void condition_unmounted(int ret, struct ltfs_volume *vol)
{
	struct ltfs_condition *c = vol->condition;

	condition_device_error(ret, vol);
	if (! c || ! c->in_service)
		return;
	format_observe(vol);
	media_observe(vol, true);
	c->in_service = false;
	c->unmounted = true;
	c->unmount_result = ret < 0 ? -ret : 0;
	condition_flush(vol);
}

/**
 * An index was written, or was not.
 */
void condition_index_result(int ret, struct ltfs_volume *vol)
{
	struct ltfs_condition *c = vol->condition;
	int lock = UNLOCKED_MAM;

	condition_device_error(ret, vol);
	if (! c || ! c->in_service)
		return;

	tape_get_cart_volume_lock_status(vol->device, &lock);
	if (ret < 0 && ! IS_SINGLE_WRITE_PERM(lock) && lock != PWE_MAM_BOTH) {
		/* Not a write perm, which the lock tells: the volume is read-only from here on
		 * and what it has in memory does not reach the tape */
		c->write_failed = -ret;
		format_observe(vol);
		condition_flush(vol);
	} else if (lock != c->lock) {
		format_observe(vol);
		condition_flush(vol);
	} else {
		/* An index takes room on the tape, too */
		condition_space_check(vol);
	}
}

/**
 * A partition may have reached an early warning. Called after writes, with the device
 * locked; it looks at what libaltfs knows and writes only when the state changed.
 */
void condition_space_check(struct ltfs_volume *vol)
{
	struct ltfs_condition *c = vol->condition;

	if (! c || ! c->in_service)
		return;
	if (space_of(ltfs_dp_id(vol), vol) != c->dp_space || space_of(ltfs_ip_id(vol), vol) != c->ip_space) {
		format_observe(vol);
		media_observe(vol, true);
		condition_flush(vol);
	}
}

/**
 * A read ended with a medium error.
 */
void condition_read_error(struct ltfs_volume *vol)
{
	struct ltfs_condition *c = vol->condition;
	struct ltfs_drive_condition *d = vol->drive_condition;

	/* The drive it happened in keeps a count, too: many cartridges that fail in one
	 * drive point at the drive */
	if (d) {
		d->read_errors++;
		get_current_timespec(&d->last_read_error);
		drive_condition_flush(vol);
	}
	if (! c)
		return;
	c->read_errors++;
	get_current_timespec(&c->last_read_error);
	condition_flush(vol);
}
