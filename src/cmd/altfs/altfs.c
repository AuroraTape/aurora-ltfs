/*
**
**  OA_Copyright_BEGIN
**
**
**  Copyright 2010, 2022 IBM Corp. All rights reserved.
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
**  OA_Copyright_END
**
*************************************************************************************
**
** COMPONENT NAME:  IBM Linear Tape File System
**
** FILE NAME:       main.c
**
** DESCRIPTION:     Implements the ltfs filesystem daemon.
**
** AUTHORS:         Brian Biskeborn
**                  IBM Almaden Research Center
**                  bbiskebo@us.ibm.com
**
**                  Lucas C. Villa Real
**                  IBM Almaden Research Center
**                  lucasvr@us.ibm.com
**
**                  Atsushi Abe
**                  IBM Tokyo Lab., Japan
**                  piste@jp.ibm.com
**
*************************************************************************************
*/
#include <syslog.h>
#include <ctype.h>
#include <dirent.h>
#include <pwd.h>
#include <grp.h>
#include <locale.h>

#include "ltfs_fuse.h"
#include "libltfs/ltfs.h"
#include "libltfs/pathname.h"
#include "libltfs/plugin.h"
#include "libltfs/dcache.h"
#include "libltfs/index_criteria.h"
#include "libltfs/kmi.h"
#include "libltfs/tape.h"
#include "libltfs/config_file.h"
#ifdef __linux__
#include <spawn.h>
#include <sys/wait.h>
#include "libaltfschanger/changer.h"

extern char **environ;
#endif

/* Defined in src/ltfs.c */
extern struct fuse_operations ltfs_ops;
/* Defined in messages/ */
extern char bin_altfs_dat[];

/**
 * Command line parsing
 */
enum {
	KEY_HELP,
	KEY_VERSION,
	KEY_VERBOSE,
};

#define LTFS_OPT(templ,offset,value) { templ, offsetof(struct ltfs_fuse_data, offset), value }
#define LTFS_OPT_KEY(templ, key)     { templ, -1U, key }

/* Forward declarations */
int single_drive_main(struct fuse_args *args, struct ltfs_fuse_data *priv);
static int tapelib_probe(struct ltfs_fuse_data *priv);
static int tapelib_main(struct fuse_args *args, struct ltfs_fuse_data *priv);

static struct fuse_opt ltfs_options_pass1[] = {
	LTFS_OPT("config_file=%s",         config_file, 0),
	FUSE_OPT_KEY("-h",                 KEY_HELP),
	FUSE_OPT_KEY("--help",             KEY_HELP),
	FUSE_OPT_KEY("-V",                 KEY_VERSION),
	FUSE_OPT_KEY("--version",          KEY_VERSION),
	FUSE_OPT_END
};

static struct fuse_opt ltfs_options[] = {
	LTFS_OPT("devname=%s",             devname, 0),
	LTFS_OPT("work_directory=%s",      work_directory, 0),
	LTFS_OPT("atime",                  atime, 1),
	LTFS_OPT("noatime",                atime, 0),
	LTFS_OPT("tape_backend=%s",        tape_backend_name, 0),
	LTFS_OPT("changer_backend=%s",     changer_backend_name, 0),
	LTFS_OPT("drives=%s",              drives, 0),
	LTFS_OPT("tapelib_data_dir=%s",    tapelib_data_dir, 0),
	LTFS_OPT("iosched_backend=%s",     iosched_backend_name, 0),
	LTFS_OPT("kmi_backend=%s",         kmi_backend_name, 0),
	LTFS_OPT("umask=%s",               force_umask, 0),
	LTFS_OPT("fmask=%s",               force_fmask, 0),
	LTFS_OPT("dmask=%s",               force_dmask, 0),
	LTFS_OPT("uid=%s",                 force_uid, 0),
	LTFS_OPT("gid=%s",                 force_gid, 0),
	LTFS_OPT("min_pool_size=%s",       force_min_pool, 0),
	LTFS_OPT("max_pool_size=%s",       force_max_pool, 0),
	LTFS_OPT("rules=%s",               index_rules, 0),
	LTFS_OPT("quiet",                  verbose, LTFS_WARN),
	LTFS_OPT("verbose=%d",             verbose, 0),
	LTFS_OPT("eject",                  eject, 1),
	LTFS_OPT("noeject",                eject, 0),
	LTFS_OPT("sync_type=%s",           sync_type_str, 0),
	LTFS_OPT("full_index_interval=%s", full_index_interval_str, 0),
	LTFS_OPT("force_mount_no_eod",     skip_eod_check, 1),
	LTFS_OPT("device_list",            device_list, 1),
	LTFS_OPT("rollback_mount=%s",      rollback_str, 0),
	LTFS_OPT("index_file=%s",          index_file, 0),
	LTFS_OPT("release_device",         release_device, 1),
	LTFS_OPT("wait_medium",            wait_medium, 1),
	LTFS_OPT("wait_medium=%s",         wait_medium_str, 0),
	LTFS_OPT("allow_other",            allow_other, 1),
	LTFS_OPT("noallow_other",          allow_other, 0),
	LTFS_OPT("ro",                     read_only, 1),
	LTFS_OPT("capture_index=%s",       capture_dir, 0),
	LTFS_OPT("index_cache_dir=%s",     index_cache_dir, 0),
	LTFS_OPT("symlink_type=%s",        symlink_str, 0),
	LTFS_OPT("scsi_append_only_mode=%s", str_append_only_mode, 0),
	FUSE_OPT_KEY("-h",                 KEY_HELP),
	FUSE_OPT_KEY("--help",             KEY_HELP),
	FUSE_OPT_KEY("-V",                 KEY_VERSION),
	FUSE_OPT_KEY("--version",          KEY_VERSION),
	FUSE_OPT_END
};

void single_drive_advanced_usage(const char *default_device, const char *default_driver,
	struct ltfs_fuse_data *priv)
{
	ltfsresult(AFS0099I);                              /* LTFS options: */
	if (default_device)
		ltfsresult(AFS0136I, default_device);          /* -o devname=<dev> (default: %s) */
	else
		ltfsresult(AFS0100I);                          /* -o devname=<dev> */
	ltfsresult(AFS0166I);                              /* a medium changer mounts its library */
	ltfsresult(AFS0105I, LTFS_CONFIG_FILE);            /* -o config_file=<file> */
	ltfsresult(AFS0101I, LTFS_DEFAULT_WORK_DIR);       /* -o work_directory=<dir> */
	ltfsresult(AFS0106I);                              /* -o atime */
	ltfsresult(AFS0122I);                              /* -o noatime */
	ltfsresult(AFS0107I, default_driver);              /* -o tape_backend=<name> */
	ltfsresult(AFS0108I, config_file_get_default_plugin("iosched", priv->config)); /* -o iosched_backend=<name> */
	ltfsresult(AFS0126I, config_file_get_default_plugin("kmi", priv->config));     /* -o kmi_backend=<name> */
	ltfsresult(AFS0109I);                              /* -o umask=<mode> */
	ltfsresult(AFS0110I);                              /* -o fmask=<mode> */
	ltfsresult(AFS0111I);                              /* -o dmask=<mode> */
	ltfsresult(AFS0112I, LTFS_MIN_CACHE_SIZE_DEFAULT); /* -o min_pool_size=<num> */
	ltfsresult(AFS0113I, LTFS_MAX_CACHE_SIZE_DEFAULT); /* -o max_pool_size=<num> */
	ltfsresult(AFS0114I);                              /* -o rules=<rule[,rule]> */
	ltfsresult(AFS0115I);                              /* -o quiet */
	ltfsresult(AFS0123I, LTFS_INFO);                   /* -o verbose=<num> */
	ltfsresult(AFS0117I);                              /* -o eject */
	ltfsresult(AFS0121I);                              /* -o noeject */
	ltfsresult(AFS0118I, LONG_MAX / 60);               /* -o sync_type=type */
	ltfsresult(AFS0147I, LTFS_FULL_INDEX_INTERVAL_DEFAULT); /* -o full_index_interval=<num> */
	ltfsresult(AFS0124I);                              /* -o force_mount_no_eod */
	ltfsresult(AFS0119I);                              /* -o device_list */
	ltfsresult(AFS0120I);                              /* -o rollback_mount */
	ltfsresult(AFS0158I);                              /* -o index_file */
	ltfsresult(AFS0125I);                              /* -o release_device */
	ltfsresult(AFS0140I);                              /* -o wait_medium[=<sec>] */
	ltfsresult(AFS0128I);                              /* -o symlink_type=type */
	ltfsresult(AFS0127I);                              /* -o capture_index */
	ltfsresult(AFS0163I);                              /* -o index_cache_dir */
	ltfsresult(AFS0167I);                              /* -o changer_backend */
	ltfsresult(AFS0168I);                              /* -o drives */
	ltfsresult(AFS0170I, TAPELIB_DEFAULT_DATA_DIR);    /* -o tapelib_data_dir */
	ltfsresult(AFS0129I);                              /* -o scsi_append_only_mode=<on|off> */
	ltfsresult(AFS0103I);                              /* -V, --version */
	ltfsresult(AFS0104I);                              /* -h, --help */
	/* TODO: future use for WORM */
	/* set worm rollback flag and rollback_str by this option */
	/* ltfsresult(14468I); */ /* -o rollback_mount_no_eod */
}

void usage(char *progname, struct ltfs_fuse_data *priv)
{
	int ret = -1;
	const char *default_driver = config_file_get_default_plugin("tape", priv->config);
	const char *default_device = NULL;

	if (! priv->tape_backend_name)
		priv->tape_backend_name = default_driver;

	if (priv->tape_backend_name) {
		ret = plugin_load(&priv->tape_plugin, "tape", priv->tape_backend_name, priv->config);
		if (ret == 0)
			default_device = ltfs_default_device_name(priv->tape_plugin.ops);
	}

	fprintf(stderr, "\n");
	single_drive_advanced_usage(default_device, default_driver, priv);
	fprintf(stderr, "\n");
	plugin_usage(progname, "tape", priv->config);
	plugin_usage(progname, "kmi", priv->config);

	if (ret == 0)
		plugin_unload(&priv->tape_plugin);
}

mode_t parse_mode(char *input)
{
	if (! input || strlen(input) != 3)
		return (mode_t)-1;
	if (input[0] < '0' || input[0] > '7' ||
		input[1] < '0' || input[1] > '7' ||
		input[2] < '0' || input[2] > '7')
		return (mode_t)-1;
	return ((input[0] - '0') << 6) | ((input[1] - '0') << 3) | (input[2] - '0');
}

uid_t parse_uid(const char *input)
{
	const char *i;
	struct passwd *pw = getpwnam(input);
	if (pw)
		return pw->pw_uid;
	if (input[0] == '\0')
		return (uid_t)-1;
	for (i=input; *i; ++i)
		if (*i < '0' || *i > '9')
			return (uid_t)-1;
	return strtoul(input, NULL, 10);
}

gid_t parse_gid(const char *input)
{
	const char *i;
	struct group *gr = getgrnam(input);
	if (gr)
		return gr->gr_gid;
	if (input[0] == '\0')
		return (gid_t)-1;
	for (i=input; *i; ++i)
		if (*i < '0' || *i > '9')
			return (gid_t)-1;
	return strtoul(input, NULL, 10);
}

size_t parse_size_t(const char *input)
{
	const char *i;
	if (input[0] == '\0')
		return 0;
	for (i=input; *i; i++)
		if (*i < '0' || *i > '9')
			return 0;
	return strtoull(input, NULL, 10);
}

/**
 * Parse permissions, including mount-time overrides. This is roughly the same behavior as
 * NTFS-3g, except that fmask and dmask override umask regardless of argument order.
 */
int permissions_setup(struct ltfs_fuse_data *priv)
{
	mode_t mode;

	/* Set defaults */
	priv->perm_override = false;
	priv->mount_uid = geteuid();
	priv->mount_gid = getegid();
	priv->file_mode = S_IFREG | 0777;
	priv->dir_mode = S_IFDIR | 0777;

	/* User ID override */
	if (priv->force_uid) {
		priv->perm_override = true;
		priv->mount_uid = parse_uid(priv->force_uid);
		if (priv->mount_uid == (uid_t)-1) {
			/* Invalid UID */
			ltfsmsg(AFS0072E, priv->force_uid);
			return -1;
		}
		free(priv->force_uid);
	}

	/* Group ID override */
	if (priv->force_gid) {
		priv->perm_override = true;
		priv->mount_gid = parse_gid(priv->force_gid);
		if (priv->mount_gid == (gid_t)-1) {
			/* Invalid GID */
			ltfsmsg(AFS0073E, priv->force_gid);
			return -1;
		}
		free(priv->force_gid);
	}

	/* Global (file and directory) permissions override */
	if (priv->force_umask) {
		priv->perm_override = true;
		mode = parse_mode(priv->force_umask);
		if (mode == (mode_t)-1) {
			/* Invalid umask */
			ltfsmsg(AFS0007E, priv->force_umask);
			return -1;
		}
		priv->file_mode = (S_IFREG | 0777) & ~mode;
		priv->dir_mode = (S_IFDIR | 0777) & ~mode;
		free(priv->force_umask);
	}

	/* File permissions override */
	if (priv->force_fmask) {
		priv->perm_override = true;
		mode = parse_mode(priv->force_fmask);
		if (mode == (mode_t)-1) {
			/* Invalid fmask */
			ltfsmsg(AFS0008E, priv->force_fmask);
			return -1;
		}
		priv->file_mode = (S_IFREG | 0777) & ~mode;
		free(priv->force_fmask);
	}

	/* Directory permissions override */
	if (priv->force_dmask) {
		priv->perm_override = true;
		mode = parse_mode(priv->force_dmask);
		if (mode == (mode_t)-1) {
			/* Invalid dmask */
			ltfsmsg(AFS0009E, priv->force_dmask);
			return -1;
		}
		priv->dir_mode = (S_IFDIR | 0777) & ~mode;
		free(priv->force_dmask);
	}

/* Uncomment to apply the current umask to the default permissions, as vfat does.
	mode = umask(0);
	umask(mode);
	if (! priv->force_umask && ! priv->force_fmask)
		priv->file_mode = (S_IFREG | 0777) & ~mode;
	if (! priv->force_umask && ! priv->force_dmask)
		priv->dir_mode = (S_IFDIR | 0777) & ~mode;
*/

	return 0;
}

int ltfs_parse_options(void *priv_data, const char *arg, int key, struct fuse_args *outargs)
{
	struct ltfs_fuse_data *priv = (struct ltfs_fuse_data *) priv_data;
	const char *fuse_options[] = { "-f", "-d", "-s", NULL };
	bool valid_fuse_option = false;
	int i;

	switch(key) {
		case KEY_VERSION:
			ltfsresult(AFS0054I, PACKAGE_NAME, PACKAGE_VERSION);
			ltfsresult(AFS0054I, "LTFS Format Specification", LTFS_INDEX_VERSION_STR);
			exit(0);
		case FUSE_OPT_KEY_OPT:
		case FUSE_OPT_KEY_NONOPT:
			for (i=0; arg && fuse_options[i]; ++i) {
				if (! strcmp(arg, fuse_options[i])) {
					valid_fuse_option = true;
					break;
				}
			}
			if (! valid_fuse_option && key == FUSE_OPT_KEY_OPT && arg && arg[0] == '-') {
				/* invalid option */
				ltfsmsg(AFS0132E, arg);
			} else
				break;
			/* fall through */
		case KEY_HELP:
		default:
			if (! priv->first_parsing_pass) {
				fuse_opt_add_arg(outargs, "-h");
				fuse_main(outargs->argc, outargs->argv, &ltfs_ops, NULL);
				usage(outargs->argv[0], priv);
				exit(key == KEY_HELP ? 0 : 1);
			}
	}

	return 1;
}

int mkdir_p(const char *path, mode_t mode)
{
	char *ptr, buf[strlen(path)+1];
	struct stat statbuf;
	int ret;

	sprintf(buf, "%s", path);
	ret = stat(path, &statbuf);
	if (ret == 0)
		return 0;

	for (ptr=(buf[0] == '/') ? &buf[1] : buf; *ptr; ++ptr) {
		bool last = ptr[1] == '\0';
		if (*ptr == '/')
			*ptr = '\0';
		if (*ptr == '\0' || last) {
			ret = mkdir(buf, mode);
			if (ret && errno != EEXIST) {
				ltfsmsg(AFS0133E, path, strerror(errno));
				return 1;
			}
			if (! last)
				*(ptr++) = '/';
		}
	}
	return 0;
}

static int create_workdir(struct ltfs_fuse_data *priv)
{
	struct stat statbuf;
	int ret;

	ret = stat(priv->work_directory, &statbuf);
	if (ret < 0) {
		ret = mkdir_p(priv->work_directory, S_IRWXU | S_IRWXG | S_IRWXO);
		if (ret < 0) {
			/* Failed to create work directory */
			ltfsmsg(AFS0005E, ret);
			return ret;
		}
	} else if (! S_ISDIR(statbuf.st_mode)) {
		/* Path exists but is not a directory */
		ltfsmsg(AFS0006E, priv->work_directory);
		return -ENOTDIR;
	}

	return 0;
}

/**
 * -o wait_medium[=<sec>]: the form with a value also enables the option
 */
int validate_wait_medium_option(struct ltfs_fuse_data *priv)
{
	char *end = NULL;

	priv->wait_medium_sec = 0;
	if (! priv->wait_medium_str)
		return 0;

	/* Digits only: strtoul() would accept leading blanks and a sign. 0 is refused, the way
	 * to wait without a limit is to give no value. */
	errno = 0;
	priv->wait_medium_sec = strtoul(priv->wait_medium_str, &end, 10);
	if (errno || ! isdigit((unsigned char)priv->wait_medium_str[0]) || *end != '\0' ||
		priv->wait_medium_sec == 0) {
		ltfsmsg(AFS0146E, priv->wait_medium_str);
		return 1;
	}

	priv->wait_medium = 1;
	return 0;
}

/**
 * -o full_index_interval=<num>: index type policy of the syncs that pass LTFS_INDEX_AUTO
 * (periodic sync, sync on close). Negative: incremental indexes only, 0: full indexes only,
 * N: N incremental indexes, then a full one.
 */
int validate_full_index_interval_option(struct ltfs_fuse_data *priv)
{
	char *end = NULL;
	const char *digits;

	priv->full_index_interval = LTFS_FULL_INDEX_INTERVAL_DEFAULT;
	if (! priv->full_index_interval_str)
		return 0;

	/* An optional minus sign and digits: strtoll() would accept leading blanks and a plus */
	digits = priv->full_index_interval_str;
	if (*digits == '-')
		digits++;
	errno = 0;
	priv->full_index_interval = strtoll(priv->full_index_interval_str, &end, 10);
	if (errno || ! isdigit((unsigned char)*digits) || *end != '\0') {
		ltfsmsg(AFS0148E, priv->full_index_interval_str);
		return 1;
	}

	return 0;
}

int validate_sync_option(struct ltfs_fuse_data *priv)
{
	char *sync_time_str, *end_time_str;

	/* Search time description and devide option string*/
	if (priv->sync_type_str) {
		priv->sync_time = -1;
		sync_time_str = strchr(priv->sync_type_str, '@');
		if (sync_time_str) {
			*sync_time_str = '\0';
			sync_time_str++;
		}
	} else {
		priv->sync_type = LTFS_SYNC_TIME;
		priv->sync_time = LTFS_SYNC_PERIOD_DEFAULT;
		return 0;
	}

	/* Detect sync type */
	if (strcasecmp(priv->sync_type_str, "time") == 0)
		priv->sync_type = LTFS_SYNC_TIME;
	else if (strcasecmp(priv->sync_type_str, "close") == 0)
		priv->sync_type = LTFS_SYNC_CLOSE;
	else if (strcasecmp(priv->sync_type_str, "unmount") == 0)
		priv->sync_type = LTFS_SYNC_UNMOUNT;
	else {
		ltfsmsg(AFS0056E, priv->sync_type_str);
		return 1;
	}

	/* If type is sync by time, convert option to sync time */
	if (priv->sync_type == LTFS_SYNC_TIME) {
		if (sync_time_str && strlen(sync_time_str) != 0) {
			errno = 0;
			priv->sync_time = strtol(sync_time_str, &end_time_str, 10);
			if (sync_time_str == end_time_str) {
				ltfsmsg(AFS0055E, sync_time_str);
				return 1;
			}
			if ((priv->sync_time == LONG_MAX || priv->sync_time == LONG_MIN) && errno != 0) {
				ltfsmsg(AFS0062E, sync_time_str);
				return 1;
			}
			if (priv->sync_time < 0) {
				ltfsmsg(AFS0061E);
				return 1;
			}
			if (priv->sync_time > (LONG_MAX / 60) || priv->sync_time < (LONG_MIN / 60)) {
				ltfsmsg(AFS0063E, priv->sync_time);
				return 1;
			}
			priv->sync_time *= 60; /* Convert minutes to seconds*/
		} else
			priv->sync_time = LTFS_SYNC_PERIOD_DEFAULT;
	} else
		priv->sync_time = LTFS_SYNC_PERIOD_DEFAULT;

	if (priv->sync_type == LTFS_SYNC_TIME && priv->sync_time == 0) {
		ltfsmsg(AFS0057I);
		priv->sync_type = LTFS_SYNC_UNMOUNT;
	}

	/* Restore original string*/
	if (sync_time_str) {
		sync_time_str--;
		*sync_time_str = '@';
	}

	return 0;
}

/* Open the device without logging anything */
static int open_device_quietly(struct ltfs_fuse_data *priv)
{
	int ret, log_level = ltfs_log_level, syslog_level = ltfs_syslog_level;

	ltfs_log_level = ltfs_syslog_level = LTFS_NONE;
	ret = ltfs_device_open(priv->devname, priv->tape_plugin.ops, priv->data);
	ltfs_log_level = log_level;
	ltfs_syslog_level = syslog_level;
	return ret;
}

/* ltfs_device_open() can fail after the backend has opened the device */
static void close_device_if_open(struct ltfs_fuse_data *priv)
{
	if (priv->data->device->backend_data)
		ltfs_device_close(priv->data);
}

/*
 * -o wait_medium: wait for a drive that cannot be opened yet. At boot udev sets the
 * permissions of a device node a moment after the node appears, and a drive powered on
 * together with the host shows up only after its own start-up. A drive another process
 * has open, and a device name or serial number that matches no drive, look the same and
 * are waited for too.
 * The retries are quiet, each would log the same errors. Once one gets further, the
 * device is opened again with its messages: the drive information on success, the
 * errors otherwise. The last attempt before the time limit logs its errors as well.
 * @param waited receives the seconds spent waiting
 * @return 0 when the device is open, -LTFS_INTERRUPTED when interrupted by a signal, or
 *         the error of the last attempt
 */
static int wait_device(struct ltfs_fuse_data *priv, unsigned long *waited)
{
	unsigned long elapsed = 0;
	bool last;
	int ret;

	if (priv->wait_medium_sec)
		ltfsmsg(AFS0154I, priv->devname, priv->wait_medium_sec);
	else
		ltfsmsg(AFS0153I, priv->devname);

	while (true) {
		if (ltfs_is_interrupted()) {
			ret = -LTFS_INTERRUPTED;
			break;
		}

		sleep(1);
		++elapsed;
		last = priv->wait_medium_sec && elapsed >= priv->wait_medium_sec;
		if (! last && elapsed % LTFS_WAIT_MEDIUM_INTERVAL)
			continue;

		if (! last) {
			ret = open_device_quietly(priv);
			if (ret == -EDEV_DEVICE_UNOPENABLE)
				continue;
			close_device_if_open(priv);
		}

		ret = ltfs_device_open(priv->devname, priv->tape_plugin.ops, priv->data);
		if (ret < 0) {
			close_device_if_open(priv);
			if (last)
				ltfsmsg(AFS0157E, priv->devname, priv->wait_medium_sec);
			else if (ret == -EDEV_DEVICE_UNOPENABLE)
				continue;   /* gone again in the meantime */
		}
		break;
	}

	*waited = elapsed;
	return ret;
}

static int show_device_list(struct ltfs_fuse_data *priv)
{
	int ret;

	/* Load tape backend */
	if (priv->tape_backend_name == NULL)
		priv->tape_backend_name = config_file_get_default_plugin("tape", priv->config);
	ret = plugin_load(&priv->tape_plugin, "tape", priv->tape_backend_name, priv->config);
	if (ret < 0) {
		ltfsmsg(AFS0050E, ret);
		return 1;
	}

	/* Print device list */
	ret = ltfs_print_device_list(priv->tape_plugin.ops);

	/* Unload tape backend */
	plugin_unload(&priv->tape_plugin);

	return ret ? 1 : 0;
}

int main(int argc, char **argv)
{
	int ret, i, cmd_args_len;
	bool is_tapelib = false;
	struct fuse_args args = FUSE_ARGS_INIT(argc, argv);
	struct ltfs_fuse_data *priv = (struct ltfs_fuse_data *) calloc(1, sizeof(struct ltfs_fuse_data));
	char *lang, **mount_options, *cmd_args;
	char *lang_unavailable = NULL;
	const char *lang_fallback = NULL;
	void *message_handle;

	priv->verbose = LTFS_INFO;
	priv->allow_other = (geteuid() == 0) ? 1 : 0;
	priv->pid_orig = getpid();
	/* The callbacks serve the files of a volume */
	priv->fsops = &volume_fsops;

	/* Check for LANG variable and set it to a working UTF-8 locale if it is unset or
	 * pointing at an uninstalled locale. Otherwise libfuse's iconv module help calls
	 * strdup(NULL) when LC_ALL/LANG cannot be loaded, which segfaults `altfs -h`. */
	lang = getenv("LANG");
	if (lang && ! setlocale(LC_ALL, lang)) {
		/* Reported once the message catalog is loaded. Copy it: setenv() below
		 * may invalidate the string getenv() returned. */
		lang_unavailable = strdup(lang);
		lang = NULL;
	}
	if (! lang) {
		static const char * const lang_candidates[] = {
			"en_US.UTF-8", "C.UTF-8", "C.utf8", "C", NULL
		};
		const char *chosen = NULL;

		for (i = 0; lang_candidates[i]; ++i) {
			if (setlocale(LC_ALL, lang_candidates[i])) {
				chosen = lang_candidates[i];
				break;
			}
		}
		if (! chosen) {
			/* The message catalog cannot be loaded without a locale */
			fprintf(stderr, "AFS0139E Cannot set the LANG environment variable\n");
			return 1;
		}
		lang_fallback = chosen;
		ret = setenv("LANG", chosen, 1);
		if (ret) {
			fprintf(stderr, "AFS0139E Cannot set the LANG environment variable\n");
			return 1;
		}
	}
	setlocale(LC_ALL, "C");

	/* Start up libltfs with the default logging level. User overrides are
	 * processed later, after command line parsing. */
	openlog("altfs", LOG_PID, LOG_USER);
	ret = ltfs_init(LTFS_INFO, true, true);
	if (ret < 0) {
		/* Failed to initialize libltfs */
		ltfsmsg(ALC0001E, ret);
	}

	/* Register messages with libltfs */
	ret = ltfsprintf_load_plugin("bin_altfs", bin_altfs_dat, &message_handle);
	if (ret < 0) {
		ltfsmsg(ALC0011E, ret);
		return 1;
	}

	/* Report the locale fallback, now that the messages are available */
	if (lang_unavailable) {
		ltfsmsg(AFS0137W, lang_unavailable);
		free(lang_unavailable);
	}
	if (lang_fallback)
		ltfsmsg(AFS0138W, lang_fallback);

	if (! priv) {
		ltfsmsg(ALC0002E, "main: private data");
		return 1;
	}

	/* Parse command line options to pick up the configuration file */
	priv->first_parsing_pass = true;
	ret = fuse_opt_parse(&args, priv, ltfs_options_pass1, ltfs_parse_options);
	if (ret < 0) {
		ltfsmsg(AFS0131E);
		return 1;
	}

	/* Load the configuration file */
	ret = config_file_load(priv->config_file, &priv->config);
	if (ret < 0) {
		ltfsmsg(ALC0009E, ret);
		return 1;
	}

	/* Bring in extra mount options set in the config file */
	mount_options = config_file_get_options("single-drive", priv->config);
	if (! mount_options)
		return 1;
	for (i=0; mount_options[i]; ++i) {
		ret = fuse_opt_insert_arg(&args, i+1, mount_options[i]);
		if (ret < 0) {
			/* Could not enable FUSE option */
			ltfsmsg(AFS0002E, mount_options[i], ret);
			return 1;
		}
		free(mount_options[i]);
	}
	free(mount_options);

	/* Parse command line options again, this time for real */
	priv->first_parsing_pass = false;
	ret = fuse_opt_parse(&args, priv, ltfs_options, ltfs_parse_options);
	if (ret < 0) {
		ltfsmsg(AFS0131E);
		return 1;
	}

	/* Set the logging level: verbose=<syslog level> * 100 + <stderr level>. Without a
	 * syslog level, syslog gets what stderr gets, up to informational messages */
	if (priv->verbose >= 100)
		ltfs_set_syslog_level(priv->verbose / 100);
	else
		ltfs_set_syslog_level(priv->verbose < LTFS_INFO ? priv->verbose : LTFS_INFO);
	ltfs_set_log_level(priv->verbose % 100);

	/* LTFS starting */
	ltfsmsg(AFS0001I, PACKAGE_NAME, PACKAGE_VERSION, priv->verbose);
	ltfsmsg(AFS0054I, "LTFS Format Specification", LTFS_INDEX_VERSION_STR);

	/* Show command line arguments */
	for (i = 0, cmd_args_len = 0 ; i < argc; i++) {
		cmd_args_len += strlen(argv[i]) + 1;
	}
	cmd_args = calloc(1, cmd_args_len + 1);
	if (!cmd_args) {
		/* Memory allocation failed */
		ltfsmsg(ALC0002E, "altfs (arguments)");
		return -ENOMEM;
	}
	strcat(cmd_args, argv[0]);
	for (i = 1; i < argc; i++) {
		strcat(cmd_args, " ");
		strcat(cmd_args, argv[i]);
	}
	ltfsmsg(AFS0081I, cmd_args);
	free(cmd_args);

	/* Show build time information */
	ltfsmsg(AFS0082I, BUILD_SYS_FOR);
	ltfsmsg(AFS0083I, BUILD_SYS_GCC);

	/* Show run time information */
	show_runtime_system_info();

	/* Show avaliable tape device list */
	if (priv->device_list) {
		ret = show_device_list(priv);
		ltfs_finish();
		return ret ? 1 : 0;
	}

	/* Validate sync option */
	ret = validate_sync_option(priv);
	if (ret != 0)
		return 1; /* Error message was already displayed */

	/* Validate wait_medium option */
	ret = validate_wait_medium_option(priv);
	if (ret != 0)
		return 1; /* Error message was already displayed */

	/* Validate full_index_interval option */
	ret = validate_full_index_interval_option(priv);
	if (ret != 0)
		return 1; /* Error message was already displayed */

	/* Print the active sync mode */
	switch(priv->sync_type) {
		case LTFS_SYNC_TIME:
			ltfsmsg(AFS0058I, "time", priv->sync_time);
			break;
		case LTFS_SYNC_CLOSE:
			ltfsmsg(AFS0059I, "close");
			break;
		case LTFS_SYNC_UNMOUNT:
			ltfsmsg(AFS0059I, "unmount");
			break;
		default:
			ltfsmsg(AFS0060E, priv->sync_type);
			return 1;
	}

	/* Enable correct permissions checking in the kernel if any permission overrides are set */
	ret = fuse_opt_add_arg(&args, "-odefault_permissions");
	if (ret < 0) {
		/* Could not enable FUSE option */
		ltfsmsg(AFS0002E, "default_permissions", ret);
		return 1;
	}

	/* Let all users access this filesystem by default */
	if (priv->allow_other) {
		ret = fuse_opt_add_arg(&args, "-oallow_other");
		if (ret < 0) {
			/* Could not enable FUSE option */
			ltfsmsg(AFS0002E, "allow_other", ret);
			return 1;
		}
	}

	/* Unlink objects from the file system instead of having them renamed to .fuse_hidden */
	ret = fuse_opt_add_arg(&args, "-ohard_remove");
	if (ret < 0) {
		/* Could not enable FUSE option */
		ltfsmsg(AFS0002E, "hard_remove", ret);
		return 1;
	}

	/* perform reads synchronously */
	ret = fuse_opt_add_arg(&args, "-osync_read");
	if (ret < 0) {
		/* Could not enable FUSE option */
		ltfsmsg(AFS0002E, "sync_read", ret);
		return 1;
	}

#ifdef __APPLE__
    /* Change MacFUSE timeout from 60 secs to 3100 secs (41mins) */
    /* 3100 secs comes from the timeout value of locate/space, it is the most longest timeout value  */
    /* in the commands used by LTFS. Actually the timeout value of locate/space is 2500 secs,        */
    /* we set the MacFUSE as the timeout value of locate/space + 10 mins. Because MacFUSE timeout    */
    /* should come after the drive command timeout.                                                  */
	ret = fuse_opt_add_arg(&args, "-odaemon_timeout=3100");
	if (ret < 0) {
		/* Could not enable FUSE option */
		ltfsmsg(AFS0002E, "daemon_timeout", ret);
		return 1;
	}
	/*
	 *  Disable vnode cache to return correct owner.
	 *  LTFS will return the owner as accessed user, vnode cache will return previous user
	 *  when the cache is hot.
	 */
	ret = fuse_opt_add_arg(&args, "-onovncache");
	if (ret < 0) {
		/* Could not enable FUSE option */
		ltfsmsg(AFS0002E, "novncache", ret);
		return 1;
	}
#endif

#if defined(__FreeBSD__)
	/*
	 * fusefs keeps atime in the kernel and pushes every update to the file
	 * system as a SETATTR after a read. altfs takes that as utimens(): the
	 * change time moves and the index becomes dirty, so reading a file
	 * alone changes its ctime and costs an index write at unmount. Linux
	 * and macFUSE send nothing; altfs keeps atime itself there (-o atime /
	 * -o noatime), and does the same here.
	 */
	ret = fuse_opt_add_arg(&args, "-onoatime");
	if (ret < 0) {
		/* Could not enable FUSE option */
		ltfsmsg(AFS0002E, "noatime", ret);
		return 1;
	}
#endif

#if FUSE_VERSION >= 28
	/* For FUSE 2.8 or higher, automatically enable big_writes */
	ret = fuse_opt_add_arg(&args, "-obig_writes");
	if (ret < 0) {
		/* Could not enable FUSE option */
		ltfsmsg(AFS0002E, "big_writes", ret);
		return 1;
	}
#endif

	/* Set up permissions based on mount options and current user information */
	ret = permissions_setup(priv);
	if (ret < 0) {
		/* Failed to set up permissions */
		ltfsmsg(AFS0003E, ret);
		usage(argv[0], priv);
		return 1;
	}

	/* -o index_file mounts an index file: on the tape in devname, or without a tape */
	if (priv->index_file) {
		if (priv->rollback_str) {
			ltfsmsg(AFS0159E);
			return 1;
		}
		if (access(priv->index_file, R_OK)) {
			ltfsmsg(AFS0160E, priv->index_file, errno);
			return 1;
		}
		priv->index_only = ! priv->devname;
	}

	/* Bring in some configuration defaults if needed */
	if (priv->tape_backend_name == NULL && ! priv->index_only) {
		priv->tape_backend_name = config_file_get_default_plugin("tape", priv->config);
		if (priv->tape_backend_name == NULL) {
			/* No driver plugin configured and no default found */
			ltfsmsg(AFS0052E);
			return 1;
		}
	}
	if (priv->iosched_backend_name == NULL)
		priv->iosched_backend_name = config_file_get_default_plugin("iosched", priv->config);
	if (priv->iosched_backend_name == NULL) {
		/* I/O scheduler plug-in is required but not configured */
		ltfsmsg(AFS0134E);
		return 1;
	}
	if (priv->kmi_backend_name == NULL)
		priv->kmi_backend_name = config_file_get_default_plugin("kmi", priv->config);
	if (priv->kmi_backend_name && strcmp(priv->kmi_backend_name, "none") == 0)
		priv->kmi_backend_name = NULL;
	if (priv->work_directory == NULL || ! strcmp(priv->work_directory, ""))
		priv->work_directory = LTFS_DEFAULT_WORK_DIR;
	if (priv->force_min_pool) {
		priv->min_pool_size = parse_size_t(priv->force_min_pool);
		if (priv->min_pool_size == 0) {
			ltfsmsg(AFS0084E);
			return 1;
		}
	} else
		priv->min_pool_size = LTFS_MIN_CACHE_SIZE_DEFAULT;
	if (priv->force_max_pool) {
		priv->max_pool_size = parse_size_t(priv->force_max_pool);
		if (priv->max_pool_size == 0) {
			ltfsmsg(AFS0085E);
			return 1;
		}
	} else
		priv->max_pool_size = LTFS_MAX_CACHE_SIZE_DEFAULT;
	if (priv->min_pool_size > priv->max_pool_size) {
		/* Min pool size cannot be greater than max pool size */
		ltfsmsg(AFS0004E, (int)priv->min_pool_size, (int)priv->max_pool_size);
		return 1;
	}

	/* Make sure work directory exists */
	ret = create_workdir(priv);
	if (ret < 0)
		return 1;

	/* Load plugins */
	if (! priv->index_only) {
		ret = plugin_load(&priv->tape_plugin, "tape", priv->tape_backend_name, priv->config);
		if (ret < 0) {
			ltfsmsg(AFS0050E, ret);
			return 1;
		}
	}
	ret = plugin_load(&priv->iosched_plugin, "iosched", priv->iosched_backend_name, priv->config);
	if (ret < 0) {
		ltfsmsg(AFS0051E, ret);
		return 1;
	}
	if (priv->kmi_backend_name) {
		ret = plugin_load(&priv->kmi_plugin, "kmi", priv->kmi_backend_name,
			priv->config);
		if (ret < 0) {
			ltfsmsg(AFS0053E, ret);
			return 1;
		}
	}

	/*
	 * The device says what it is: a medium changer mounts its tape library, anything else
	 * is the drive of one tape.
	 */
	if (priv->devname && ! priv->index_only) {
		ret = tapelib_probe(priv);
		if (ret < 0)
			return 1;
		is_tapelib = (ret > 0);
	}
	if (priv->drives && ! is_tapelib) {
		/* -o drives names the drives of a tape library */
		ltfsmsg(AFS0169E, priv->devname ? priv->devname : "");
		return 1;
	}
	if (is_tapelib && priv->index_cache_dir && priv->capture_dir) {
		/* As for a single drive, where the mount of the volume says so: here no volume is
		 * mounted before a request, which would be the first to fail */
		ltfsmsg(AFS0162E);
		return 1;
	}

	/* Make sure we have a device name */
	if (! priv->devname && ! priv->index_only) {
		priv->devname = ltfs_default_device_name(priv->tape_plugin.ops);
		if (! priv->devname) {
			/* The backend \'%s\' does not have a default device */
			ltfsmsg(AFS0010E, priv->tape_backend_name);
			return 1;
		}
	}

	/* Initialize filesystem component in libltfs */
	ret = ltfs_fs_init();
	if (ret)
		return 1;

	/* Invoke the single drive main operations */
	ret = ltfs_mutex_init(&priv->file_table_lock);
	if (ret) {
		/*  Cannot initialize open file table */
		ltfsmsg(AFS0089E);
		return 1;
	}
	if (is_tapelib)
		ret = tapelib_main(&args, priv);
	else
		ret = single_drive_main(&args, priv);

	/* Unload plugins */
	plugin_unload(&priv->iosched_plugin);
	if (priv->kmi_backend_name)
		plugin_unload(&priv->kmi_plugin);
	plugin_unload(&priv->tape_plugin);

	/* Free data structures */
	ltfsprintf_unload_plugin(message_handle);
	ltfs_finish();
	config_file_free(priv->config);
	free(priv);
	fuse_opt_free_args(&args);

	return ret;
}

/* single_drive_setup() ended the command without anything to mount */
#define SETUP_NOTHING_TO_SERVE 2

/* A failed setup closes the device, except in a library parent: it keeps the drive
 * so the failure can be looked at, recovered or retried in the same process */
static void setup_release(struct ltfs_fuse_data *priv)
{
	if (! priv->in_tapelib)
		ltfs_volume_free(&priv->data);
}

/**
 * First half of a single drive mount: open the device, load the tape and mount the volume
 * in memory. Nothing is mounted on the mount point yet.
 * A library mount calls this in the parent and forks afterwards.
 * @return 0 when the volume is ready to be served by single_drive_serve(),
 *         SETUP_NOTHING_TO_SERVE when the command is done without a mount,
 *         another positive value on failure (priv->setup_error has the libaltfs code if known)
 */
int single_drive_setup(struct fuse_args *args, struct ltfs_fuse_data *priv)
{
	int ret, altret, fd = -1;
	char *index_rules_utf8;
	char *fsname_base = "-ofsname=ltfs:";
	char *fsname;
	char *invalid_start;
#ifdef __APPLE__
	char *opt_volname = NULL;
#endif
	bool is_worm = false, is_ro = false;

	if (priv->devname) {
		fsname = calloc(1, strlen(fsname_base) + strlen(priv->devname) + 1);
	} else if (priv->index_file) {
		fsname = calloc(1, strlen(fsname_base) + strlen(priv->index_file) + 1);
	} else {
		fsname = calloc(1, strlen(fsname_base) + 1);
	}
	if (!fsname) {
		/* Memory allocation failed */
		ltfsmsg(ALC0002E, "fsname");
		return -ENOMEM;
	}
	priv->setup_error = 0;

	/*  Setup signal handler to terminate cleanly.
	 *  The handlers are process wide: in a library parent they belong to its FUSE session */
	ret = priv->in_tapelib ? 0 : ltfs_set_signal_handlers();
	if (ret < 0) {
		ltfsmsg(ALC0012E);
		return 1;
	}

	/* Validate rollback_mount option */
	if (priv->rollback_str) {
		errno = 0;
		priv->rollback_gen = strtoul(priv->rollback_str, &invalid_start, 0);
		if( (*invalid_start != '\0') || priv->rollback_gen == 0 ) {
			ltfsmsg(AFS0076E, priv->rollback_str);
			return 1;
		}
	}

	/* Validate append_only_mode */
	if (priv->str_append_only_mode) {
		if (strcasecmp(priv->str_append_only_mode, "on") == 0)
			priv->append_only_mode = 1;
		else if (strcasecmp(priv->str_append_only_mode, "off") == 0)
			priv->append_only_mode = 0;
		else {
			ltfsmsg(AFS0090E, priv->str_append_only_mode);
			return 1;
		}
	} else
		priv->append_only_mode = 1;

	if (priv->eject == 0 && priv->append_only_mode != 0) {
		/* Append only mode need to eject a cartridge at unmount to clear the mode on drive setting */
		/* To avoid cartridge ejection at unmount, disable append only mode at the moount with noeject option */
		priv->append_only_mode = 0;
		ltfsmsg(AFS0080I);
	}

	/* If the local inode space is big enough, have FUSE pass through our UIDs as inode
	 * numbers instead of generating its own. */
	if (sizeof(ino_t) >= 8) {
		ret = fuse_opt_add_arg(args, "-ouse_ino");
		if (ret < 0) {
			/* Could not enable FUSE option */
			ltfsmsg(AFS0002E, "use_ino", ret);
			return 1;
		}
	}

	/* Set file system name to "ltfs:devname" in case FUSE doesn't pick it up */
	strcpy(fsname, fsname_base);
	if (priv->devname) {
		strcat(fsname, priv->devname);
	} else if (priv->index_file) {
		strcat(fsname, priv->index_file);
	}
	ret = fuse_opt_add_arg(args, fsname);
	if (ret < 0) {
		/* Could not enable FUSE option */
		ltfsmsg(AFS0002E, "fsname", ret);
		return 1;
	}

	/* Allocate the LTFS volume structure */
	if (! priv->data && ltfs_volume_alloc("altfs", &priv->data) < 0) {
		/* Could not allocate LTFS volume structure */
		ltfsmsg(AFS0011E);
		return 1;
	}
	ltfs_use_atime(priv->atime, priv->data);
	ltfs_set_work_dir(priv->work_directory, priv->data);

	if (priv->devname) {
		unsigned long device_waited = 0;

		/* A library parent opens the drive once and keeps it over the mounts */
		ret = priv->device_opened ? 0 :
			ltfs_device_open(priv->devname, priv->tape_plugin.ops, priv->data);
		if (ret == -EDEV_DEVICE_UNOPENABLE && priv->wait_medium && ! priv->release_device) {
			ret = wait_device(priv, &device_waited);
			if (ret == -LTFS_INTERRUPTED) {
				ltfs_volume_free(&priv->data);
				ltfsmsg(AFS0156I);
				return SETUP_NOTHING_TO_SERVE;
			} else if (ret == 0)
				ltfsmsg(AFS0155I);
		}
		if (ret < 0) {
			/* Could not open device */
			ltfsmsg(ALC0005E, priv->devname);
			priv->setup_error = ret;
			ltfs_volume_free(&priv->data);
			return 1;
		}
		priv->device_opened = true;

		if (priv->release_device) {
			/* The reservation is released by the close, also when the unload failed */
			ret = ltfs_release_medium(priv->data);
			ltfs_device_close(priv->data);
			ltfs_volume_free(&priv->data);
			return (ret < 0) ? 1 : SETUP_NOTHING_TO_SERVE;
		}

		/* Parse backend options */
		if (ltfs_parse_tape_backend_opts(args, priv->data)) {
			/* Backend option parsing failed */
			ltfsmsg(AFS0012E);
			setup_release(priv);
			return 1;
		}

		if (priv->kmi_backend_name) {
			if (kmi_init(&priv->kmi_plugin, priv->data) < 0) {
				/* Encryption function disabled. */
				ltfsmsg(AFS0074E);
				setup_release(priv);
				return 1;
			}

			if (ltfs_parse_kmi_backend_opts(args, priv->data)) {
				/* Backend option parsing failed */
				ltfsmsg(AFS0075E);
				setup_release(priv);
				return 1;
			}

			if (tape_clear_key(priv->data->device, priv->data->kmi_handle) < 0)
				return 1;
		}

		/* Setup tape drive */
		ltfs_load_tape(priv->data);
		ret = ltfs_wait_device_ready(priv->data);
		if (ret == -EDEV_NO_MEDIUM && priv->wait_medium) {
			/*
			 * Only an empty drive is waited for. Every other error, and a medium that turns
			 * out to be unusable once it is there, fails as it does without the option.
			 * The drive is already reserved by ltfs_device_open(); ltfs_volume_free()
			 * closes the device and releases it on every exit from here.
			 */
			/* One time limit for the drive and the cartridge; 0 would mean no limit */
			unsigned long remaining = priv->wait_medium_sec == 0 ? 0 :
				priv->wait_medium_sec > device_waited ? priv->wait_medium_sec - device_waited : 1;

			if (remaining)
				ltfsmsg(AFS0142I, remaining);
			else
				ltfsmsg(AFS0141I);

			ret = ltfs_wait_medium(remaining, priv->data);
			if (ret == -LTFS_INTERRUPTED) {
				/* Asked to stop before there was anything to mount: not a failure */
				ltfs_volume_free(&priv->data);
				ltfsmsg(AFS0144I);
				return SETUP_NOTHING_TO_SERVE;
			} else if (ret == -EDEV_NO_MEDIUM) {
				ltfsmsg(AFS0145E, priv->wait_medium_sec);
			} else if (ret == 0) {
				/* The drive may still be loading the cartridge on its own: LOAD returns
				 * when that is done, like for a cartridge a library has just inserted */
				ltfsmsg(AFS0143I);
				ltfs_load_tape(priv->data);
				ret = ltfs_wait_device_ready(priv->data);
			}
		}
		if (ret < 0) {
			ltfsmsg(AFS0068E);
			priv->setup_error = ret;
			setup_release(priv);
			return 1;
		}

		priv->data->append_only_mode = (bool)priv->append_only_mode;
		ret = ltfs_setup_device(priv->data);
		if (ret) {
			ltfsmsg(AFS0068E);
			priv->setup_error = ret;
			setup_release(priv);
			return 1;
		}

		/* Check EOD validation is skipped or not */
		if (priv->skip_eod_check) {
			ltfsmsg(AFS0069I);
			ltfsmsg(AFS0070I);
			ltfs_set_eod_check(! priv->skip_eod_check, priv->data);
		}

		/* Index type policy of the periodic sync and the sync on close */
		ltfs_set_full_index_interval(priv->full_index_interval, priv->data);
		if (priv->full_index_interval_str)
			ltfsmsg(AFS0149I, (long long)priv->full_index_interval);

		/* Validate symbolic link type */
		priv->data->livelink = false;
		if (priv->symlink_str) {
			if (strcasecmp(priv->symlink_str, "live") == 0)
				priv->data->livelink = true;
			else if (strcasecmp(priv->symlink_str, "posix") == 0)
				priv->data->livelink = false;
			else {
				ltfsmsg(AFS0078E, priv->symlink_str);
				return 1;
			}
			ltfsmsg(AFS0077I, priv->symlink_str);
		}

		/* Keep a copy of the last index on disk and mount from it when it is current */
		if (priv->index_cache_dir) {
			if (priv->capture_dir) {
				ltfsmsg(AFS0162E);
				setup_release(priv);
				return 1;
			}
			/* Either failure has reported itself */
			if (mkdir_p(priv->index_cache_dir, S_IRWXU | S_IRGRP | S_IXGRP) != 0 ||
				ltfs_set_index_cache_dir(priv->index_cache_dir, priv->data) < 0) {
				setup_release(priv);
				return 1;
			}
		}

		/* Mount the volume */
		ltfs_set_traverse_mode(TRAVERSE_BACKWARD, priv->data);
		if (priv->index_file) {
			if (ltfs_mount_indexfile(priv->index_file, true, priv->data) < 0) {
				ltfsmsg(AFS0013E, "index file");
				setup_release(priv);
				return 1;
			}
		} else {
			ret = ltfs_mount(false, false, false, false, priv->rollback_gen, priv->data);
			if (ret < 0) {
				ltfsmsg(AFS0013E, "device");
				priv->setup_error = ret;
				setup_release(priv);
				return 1;
			}
		}

		ret = tape_get_worm_status(priv->data->device, &is_worm);
		if (ret != 0 || is_worm) {
			ltfsmsg(AFS0091E, ret);
			setup_release(priv);
			return 1;
		}

		/* Set up index criteria */
		if (priv->index_rules) {
			ret = pathname_format(priv->index_rules, &index_rules_utf8, false, false);
			if (ret < 0) {
				/* Could not format data placement rules. */
				ltfsmsg(AFS0015E, ret);
				setup_release(priv);
				return 1;
			}
			ret = ltfs_override_policy(index_rules_utf8, false, priv->data);
			free(index_rules_utf8);
			if (ret == -LTFS_POLICY_IMMUTABLE) {
				/* Volume doesn't allow override. Ignoring user-specified criteria. */
				ltfsmsg(AFS0014W);
			} else if (ret < 0) {
				/* Could not parse data placement rules */
				ltfsmsg(AFS0016E, ret);
				setup_release(priv);
				return 1;
			}
		}

		/* Configure I/O scheduler cache */
		ltfs_set_scheduler_cache(priv->min_pool_size, priv->max_pool_size, priv->data);

		/* mount read-only if underlying medium is write-protected */
		ret = ltfs_get_tape_readonly(priv->data);
		switch (ret) {
			case 0:
			case -LTFS_WRITE_PROTECT:
			case -LTFS_WRITE_ERROR:
			case -LTFS_NO_SPACE:
			case -LTFS_LESS_SPACE:
			case -LTFS_RDONLY_DEN_DRV:
				/* Do nothing */
				break;
			default:
				/* Fail immidiatly when return code is NOT success or NOT possible R/O related errors */
				/* Could not get read-only status of medium */
				ltfsmsg(AFS0017E);
				setup_release(priv);
				return 1;
				break;
		}
	} else {
		/* try to mount from index file (meta-only mount) */
		if (ltfs_mount_indexfile(priv->index_file, false, priv->data) < 0) {
			ltfsmsg(AFS0013E, "index file");
			setup_release(priv);
			return 1;
		}
		ret = 0;
	}

	if (ret < 0 || priv->rollback_gen || priv->index_file) {
		switch (ret) {
			case -LTFS_WRITE_PROTECT:
			case -LTFS_WRITE_ERROR:
			case -LTFS_NO_SPACE:
				altret = ltfs_get_partition_readonly(ltfs_ip_id(priv->data), priv->data);
				switch (altret) {
					case -LTFS_WRITE_PROTECT:
					case -LTFS_WRITE_ERROR:
						/* The tape is really write protected */
						ltfsmsg(AFS0018I);
						break;
					case -LTFS_NO_SPACE:
						/* The index partition is in early warning zone. To be mounted read-only */
						ltfsmsg(AFS0066I);
						break;
					default:  /* 0 or -LTFS_LESS_SPACE */
						/* The data partition may be in early warning zone. To be mounted read-only */
						ltfsmsg(AFS0067I);
						break;
				}
				is_ro = true;
				break;
			case -LTFS_LESS_SPACE:
				/* Medium has no space to write data. Mounting as R/W for modifying meta-data */
				ltfsmsg(AFS0064I);
				break;
			case -LTFS_RDONLY_DEN_DRV:
				/* Medium is Read-Only in this device */
				ltfsmsg(AFS0071I);
				is_ro = true;
				break;
			default:
				if (!ret && priv->rollback_gen) {
					/* Rollback mount is specified */
					ltfsmsg(AFS0065I, priv->rollback_gen);
					is_ro = true;
				} else if (!ret && priv->index_file) {
					if (priv->devname) {
						/* The tape is mounted with an index file */
						ltfsmsg(AFS0094I, priv->index_file);
					} else {
						/* The index file is mounted without a tape */
						ltfsmsg(AFS0092I, priv->index_file);
					}
					is_ro = true;
				} else {
					/* Unexpected condition */
					ltfsmsg(AFS0093E, ret);
					setup_release(priv);
					return 1;
				}
				break;
		}
	}

	if (priv->read_only) {
		/* Read-only mount is specified */
		ltfsmsg(AFS0152I);
		/* Enforced by libltfs too: a FUSE implementation may not honor -o ro
		 * (macFUSE's FSKit backend passes writes through) */
		ltfs_set_readonly_mount(true, priv->data);
		is_ro = true;
	}

	if (is_ro) {
		ret = fuse_opt_add_arg(args, "-oro");
		if (ret < 0) {
			/* Could not set FUSE option */
			ltfsmsg(AFS0002E, "ro", ret);
			setup_release(priv);
			return 1;
		}
	}

	/* Configure index capturing */
	if (priv->capture_dir) {
		if (HAVE_BARCODE(priv->data))
			ret = asprintf(&priv->data->index_cache_path_w, "%s/%s.index.xml",
						   priv->capture_dir, priv->data->label->barcode);
		else
			ret = asprintf(&priv->data->index_cache_path_w, "%s/%s.index.xml",
						   priv->capture_dir, priv->data->label->vol_uuid);

		if (ret > 0) {
			fd = open(priv->data->index_cache_path_w, O_WRONLY | O_BINARY | O_CREAT,
					  S_IRUSR | S_IWUSR | S_IRGRP | S_IWGRP);
			if (fd < 0) {
				ltfsmsg(AFS0095W, priv->capture_dir, errno);
				free(priv->data->index_cache_path_w);
				priv->data->index_cache_path_w = NULL;
			} else {
				ltfsmsg(AFS0096I, priv->data->index_cache_path_w);
				close(fd);
				fd = -1;
			}
		} else {
			ltfsmsg(ALC0002E, "capture_dir");
			setup_release(priv);
			return 1;
		}
	} else {
		if (! priv->index_cache_dir)
			ltfsmsg(AFS0097I);
		ret = 0;
	}

	/*  Cleanup signal handler */
	ret = priv->in_tapelib ? 0 : ltfs_unset_signal_handlers();
	if (ret < 0) {
		ltfsmsg(ALC0013E);
		setup_release(priv);
		return 1;
	}

#ifdef __APPLE__
	/*
	 *  Set the volume name (logical) when LTFS runs on OS X
	 */
	if (priv->data->index->volume_name.name) {
		ret = asprintf(&opt_volname, "-ovolname=%s(%s)", priv->data->index->volume_name.name, "ltfs");
		if (ret < 0) {
			/* Memory allocation failed */
			ltfsmsg(ALC0002E, "option string for volume name");
			setup_release(priv);
			return 1;
		}

		ret = fuse_opt_add_arg(args, opt_volname);
		if (ret < 0) {
			/* Could not set FUSE option */
			ltfsmsg(AFS0002E, "volname", ret);
			setup_release(priv);
			free(opt_volname);
			return 1;
		}
		free(opt_volname);
	}
#endif

	return 0;
}

/**
 * Second half of a single drive mount: serve the volume mounted by single_drive_setup()
 * on the mount point in args until it is unmounted, then close the volume.
 * In a library child (priv->in_tapelib) the device is left as it is: the parent holds the
 * same open file description and the reservation, and takes the drive back when the child exits.
 */
int single_drive_serve(struct fuse_args *args, struct ltfs_fuse_data *priv)
{
	int ret;
	char *mountpoint = NULL;
	struct fuse_args tmpa=FUSE_ARGS_INIT(0, NULL);
	int i;
	int foreground = 0;


	/* Get and store mount point */
	for ( i=0; i<args->argc; i++) {
		ret = fuse_opt_add_arg(&tmpa, args->argv[i]);
		if (ret < 0) {
			ltfsmsg(AFS0079E, ret);
			fuse_opt_free_args(&tmpa);
			ltfs_volume_free(&priv->data);
			return 1;
		}
	}
	ret = fuse_parse_cmdline( &tmpa, &mountpoint, NULL, &foreground);
	fuse_opt_free_args(&tmpa);
	if (ret < 0 || mountpoint == NULL) {
		ltfsmsg(AFS0079E, ret);
		ltfs_volume_free(&priv->data);
		return 1;
	}
	priv->data->mountpoint = mountpoint;
	priv->data->mountpoint_len = strlen(mountpoint);

#ifdef __APPLE__
	/*
	 * macFUSE 5.4.0 keeps the daemonizing parent alive until the mount,
	 * including the FUSE INIT exchange, has completed. The parent's
	 * SCSITaskUserClient blocks the reopen in the forked child (the kernel
	 * allows one user client per device), so close the device here and let
	 * ltfs_fuse_mount() reopen it in the process that serves the requests
	 * (see #157).
	 */
	if (priv->devname && !foreground) {
		ltfsmsg(AFS0151I);
		ltfs_device_close_raw(priv->data);
		priv->device_closed = true;
	}
#endif

	/* now we can safely call FUSE */
	ltfsmsg(AFS0086I);
	ltfsmsg(AFS0087I);
	ltfsmsg(AFS0088I);
	ret = fuse_main(args->argc, args->argv, &ltfs_ops, priv);
	if (ret != 0) {
		ltfsmsg(AFS0098W, ret);
	}

#ifdef __APPLE__
	/*
	 * fuse_main() failed before the forked child took the device over
	 * (e.g. the FUSE mount itself failed). Reopen so the eject and the
	 * close below can talk to the drive. The daemonizing parent never
	 * gets here: it exits inside fuse_daemonize() once the mount result
	 * is known, so the ret check is only a guard against reopening a
	 * device that a running daemon owns.
	 */
	if (priv->device_closed && ret != 0) {
		if (ltfs_device_reopen(priv->devname, priv->data) == 0)
			priv->device_closed = false;
	}
#endif

	/* A library child ends here. It has handlers of its own, and the device belongs to
	 * the parent. */
	if (priv->in_tapelib)
		return ret;

	/*  Setup signal handler again to terminate cleanly */
	ret = ltfs_set_signal_handlers();
	if (ret < 0) {
		ltfsmsg(ALC0012E);
		return 1;
	}

	if (priv->devname && priv->eject)
		ltfs_eject_tape(false, priv->data);

	/* close the volume */
	if (priv->devname)
		ltfs_device_close(priv->data);
	ltfs_volume_free(&priv->data);
	ltfs_unset_signal_handlers();

	return ret;
}

int single_drive_main(struct fuse_args *args, struct ltfs_fuse_data *priv)
{
	int ret;

	ret = single_drive_setup(args, priv);
	if (ret == SETUP_NOTHING_TO_SERVE)
		return 0;
	else if (ret)
		return ret;

	return single_drive_serve(args, priv);
}

#ifndef __linux__

/*
 * The mount of a tape library is for Linux: it finds its volumes in /proc, and the process of
 * a volume mounts on top of a directory of the file system of the library. Elsewhere no device
 * is the medium changer of a library, and altfs mounts the single drive it is given.
 */
static int tapelib_probe(struct ltfs_fuse_data *priv)
{
	(void) priv;
	return 0;
}

static int tapelib_main(struct fuse_args *args, struct ltfs_fuse_data *priv)
{
	(void) args;
	(void) priv;
	return 1;
}

#else /* __linux__ */

/*
 * The mount of a tape library (altfs -o devname=<medium changer>). libaltfschanger has the
 * library: its tree of files (tapelib_fsops), its actions and its volumes. Here is what is of
 * FUSE: the tree is served by this process, and each mounted volume by a child process, as a
 * file system of its own on the directory <BARCODE> of the tree, the way altfs serves a
 * single drive.
 */

/* The options as given, without the mount point: for the volumes */
static struct fuse_args tapelib_vol_args;
static char *tapelib_mountpoint;

/* What is kept for the volumes of one drive */
struct tapelib_mount {
	struct ltfs_fuse_data priv;   /* the options of the command, and the volume of the drive */
	struct fuse_args args;        /* for the volume that is mounted now */
	char *serial;
};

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

static int add_arg(struct fuse_args *args, const char *arg)
{
	int ret = fuse_opt_add_arg(args, arg);

	if (ret < 0)
		ltfsmsg(AFS0002E, arg, ret);
	return ret;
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

static char *tapelib_volume_path(const char *barcode)
{
	char *path;

	return asprintf(&path, "%s/%s", tapelib_mountpoint, barcode) < 0 ? NULL : path;
}

/* tapelib_host.prepare: the volume gets the options of the command, and the drive that is
 * open already */
static int tapelib_prepare(const char *barcode, const char *serial, struct ltfs_volume *vol, bool read_only,
						   void **mount, void *arg)
{
	struct ltfs_fuse_data *priv = arg;
	struct tapelib_mount *m = *mount;
	char *path;
	int ret;

	if (! m) {
		m = calloc(1, sizeof(*m));
		if (m)
			m->serial = strdup(serial);
		if (m) {
			m->priv = *priv;
			m->priv.in_tapelib = true;
			m->priv.tapelib = NULL;
			m->priv.fsops = &volume_fsops;
			m->priv.file_table = NULL;
			m->serial = strdup(serial);
		}
		if (! m || ! m->serial || ltfs_mutex_init(&m->priv.file_table_lock)) {
			if (m)
				free(m->serial);
			free(m);
			return -LTFS_NO_MEMORY;
		}
		*mount = m;
	}
	m->priv.devname = m->serial;
	m->priv.data = vol;
	m->priv.device_opened = true;
	m->priv.read_only = read_only;
	m->priv.index_cache_dir = priv->index_cache_dir;

	path = tapelib_volume_path(barcode);
	if (! path)
		return -LTFS_NO_MEMORY;
	/* libfuse opens the mount point to see that it is empty, and ENXIO is the answer to
	 * everything inside <BARCODE> here: nonempty skips that look */
	fuse_opt_free_args(&m->args);
	ret = copy_args(&tapelib_vol_args, &m->args);
	if (ret == 0 && (fuse_opt_add_arg(&m->args, path) < 0 || fuse_opt_add_arg(&m->args, "-f") < 0 ||
					 fuse_opt_add_arg(&m->args, "-ononempty") < 0))
		ret = -LTFS_NO_MEMORY;
	free(path);
	if (ret < 0)
		return ret;

	if (single_drive_setup(&m->args, &m->priv) != 0)
		return m->priv.setup_error ? m->priv.setup_error : -LTFS_MOUNT_ERR;
	return 0;
}

/* tapelib_host.serve: in the child, which has this thread alone */
static int tapelib_serve(void *mount, void *arg)
{
	struct tapelib_mount *m = mount;
	struct sigaction sa;
	sigset_t none;
	(void) arg;

	serving = &m->priv;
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
	/* The drive is open in this process too: the mount has nothing to open again */
	m->priv.pid_orig = getpid();
	return single_drive_serve(&m->args, &m->priv);
}

/* tapelib_host.is_served */
static bool tapelib_is_served(const char *barcode, void *arg)
{
	char *path = tapelib_volume_path(barcode);
	bool served = path && is_mounted(path);
	(void) arg;

	free(path);
	return served;
}

/* tapelib_host.release: a plain unmount, which the kernel refuses while a file is open or a
 * process is inside; a lazy one for what a child that died left behind */
static bool tapelib_release(const char *barcode, bool lazy, void *arg)
{
	char *path = tapelib_volume_path(barcode);
	bool done = path && run_fusermount(path, lazy);
	(void) arg;

	free(path);
	return done;
}

/* tapelib_host.forget */
static void tapelib_forget(void *mount, void *arg)
{
	struct tapelib_mount *m = mount;
	(void) arg;

	fuse_opt_free_args(&m->args);
	ltfs_mutex_destroy(&m->priv.file_table_lock);
	free(m->serial);
	free(m);
}

/* tapelib_host.caller_uid: of the request that FUSE is serving in this thread */
static uid_t tapelib_caller_uid(void *arg)
{
	struct fuse_context *ctx = fuse_get_context();
	(void) arg;

	return ctx ? ctx->uid : getuid();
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
static int tapelib_probe(struct ltfs_fuse_data *priv)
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
static int tapelib_main(struct fuse_args *args, struct ltfs_fuse_data *priv)
{
	const char *backend = priv->changer_backend_name;
	struct libltfs_plugin plugin;
	struct tapelib_opts opts;
	struct tapelib *tl = NULL;
	char *fsname = NULL;
	int ret, rc = 1;

	/* tapelib_probe() found the backend and the changer a moment ago */
	if (! backend)
		backend = config_file_get_default_plugin("changer", priv->config);
	memset(&plugin, 0, sizeof(plugin));
	ret = plugin_load(&plugin, "changer", backend, priv->config);
	if (ret < 0) {
		ltfsmsg(AFS0164E, backend, ret);
		return 1;
	}

	/* A volume is mounted with the options of this command, on a directory under this
	 * mount point */
	if (copy_args(args, &tapelib_vol_args) < 0) {
		ltfsmsg(ALC0002E, "arguments");
		goto out_plugin;
	}
	if (fuse_parse_cmdline(&tapelib_vol_args, &tapelib_mountpoint, NULL, NULL) < 0 || ! tapelib_mountpoint) {
		ltfsmsg(AFS0079E, -1);
		goto out_args;
	}

	memset(&opts, 0, sizeof(opts));
	opts.devname = priv->devname;
	opts.changer_ops = plugin.ops;
	opts.tape_ops = priv->tape_plugin.ops;
	opts.args = args;
	opts.drives = priv->drives;
	opts.data_dir = priv->tapelib_data_dir;
	/* The copies of the indexes go to the cache of the library unless an option names
	 * another place, or asks for the capture of the indexes, which does not go with the
	 * cache */
	opts.index_cache = ! priv->index_cache_dir && ! priv->capture_dir;
	opts.read_only = priv->read_only;
	opts.mountpoint = tapelib_mountpoint;
	opts.host.prepare = tapelib_prepare;
	opts.host.serve = tapelib_serve;
	opts.host.is_served = tapelib_is_served;
	opts.host.release = tapelib_release;
	opts.host.forget = tapelib_forget;
	opts.host.caller_uid = tapelib_caller_uid;
	opts.host.priv = priv;
	if (tapelib_open(&tl, &opts) < 0)
		goto out_args;
	if (opts.index_cache && tapelib_cache_dir(tl))
		priv->index_cache_dir = (char *) tapelib_cache_dir(tl);

	if (asprintf(&fsname, "-ofsname=altfs-library:%s", tapelib_serial(tl)) < 0) {
		fsname = NULL;
		ltfsmsg(ALC0002E, "fsname");
		goto out_close;
	}
	/* Every lookup asks this process: what is in the library changes under the kernel */
	if (add_arg(args, fsname) < 0 ||
		add_arg(args, "-oentry_timeout=0") < 0 ||
		add_arg(args, "-oattr_timeout=0") < 0 ||
		add_arg(args, "-onegative_timeout=0") < 0)
		goto out_close;

	/* The callbacks of ltfs_fuse.c serve the tree of the library through its table */
	priv->tapelib = tl;
	priv->fsops = &tapelib_fsops;
	rc = fuse_main(args->argc, args->argv, &ltfs_ops, priv);
	priv->tapelib = NULL;

out_close:
	if (opts.index_cache)
		priv->index_cache_dir = NULL;
	tapelib_close(tl);
	free(fsname);
out_args:
	fuse_opt_free_args(&tapelib_vol_args);
	free(tapelib_mountpoint);
	tapelib_mountpoint = NULL;
out_plugin:
	plugin_unload(&plugin);
	return rc;
}

#endif /* __linux__ */
