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
** FILE NAME:       utils/ltfsck.c
**
** DESCRIPTION:     Utility to check/recovery/rollback an LTFS volume.
**
** AUTHOR:          Atsushi Abe
**                  IBM Yamato, Japan
**                  PISTE@jp.ibm.com
**
*************************************************************************************
*/

#ifdef mingw_PLATFORM
#include "libltfs/arch/win/win_util.h"
#else
#include <uuid/uuid.h>
#include <syslog.h>
#endif /* mingw_PLATFORM */

#include <getopt.h>

#include "libltfs/ltfs_fuse_version.h"
#include <fuse.h>

#include <sys/param.h>
#include "libltfs/ltfs_internal.h"
#include "libltfs/ltfs.h"
#include "libltfs/plugin.h"
#include "libltfs/tape.h"
#include "libltfs/arch/time_internal.h"
#include "libltfs/kmi.h"
#include "libltfs/ltfs_check.h"

#ifdef __APPLE__
#include "libltfs/arch/osx/osx_string.h"
#endif

#ifdef mingw_PLATFORM
char *bin_altfsck_dat;
#else
extern char bin_altfsck_dat[];
#endif

/**< Operation mode */
enum {
	MODE_CHECK,
	MODE_VERIFY,
	MODE_ROLLBACK,
	MODE_LIST_POINT
};

/**< Search mode for index */
enum {
	SEARCH_NONE,
	SEARCH_BY_GEN,
};

struct other_check_opts {
	struct config_file *config;           /**< Configurate data read from the global LTFS config file. */
	char               *devname;          /**< Device to format */
	char               *backend_path;     /**< Path to tape backend shared library */
	char               *kmi_backend_name; /**< Name or path to the key manager interface backend library */
	int                op_mode;           /**< Operation mode */
	int                search_mode;       /**< Search mode for index */
	char               *str_gen;          /**< Rollback point specified by command line (generation)*/
	unsigned int       point_gen;         /**< Rollback point (generation) */
	bool               erase_history;     /**< overwrite existing data at rollback */
	bool               recover_blocks;    /**< Recover unreferenced blocks at the ends of the partitions? */
	bool               deep_recovery;     /**< Recover EOD missing cartridge? */
	int                verbosity;          /**< Print extra messages? */
	char               *prg_name;         /**< Program name */
	bool               quiet;             /**< Suppress information messages */
	int                verbose;           /**< --verbose=<level>, -1 when not given */
	int                traverse_mode;     /**< Traverse strategy for listing index */
	bool               full_index_info;   /**< Print full index infomation in list mode */
	char               *capture_dir;      /**< Capture index in list mode and it's directory */
	bool               salvage_points;    /**< List rollback points from no-EOD cartridge? */
};

/* Forward declarations */
int ltfsck(struct ltfs_volume *vol, struct other_check_opts *opt, void *args);
int check_ltfs_volume(struct ltfs_volume *vol, struct other_check_opts *opt);
int rollback(struct ltfs_volume *vol, struct other_check_opts *opt);
int list_rollback_points(struct ltfs_volume *vol, struct other_check_opts *opt);
int _ltfsck_validate_options(struct other_check_opts *opt);
void print_criteria_info(struct ltfs_volume *vol);

/* Command line options */
static const char *short_options = "i:e:g:v:rnfzlmjkqhoV";
static struct option long_options[] = {
	{"config",               1, 0, 'i'},
	{"backend",              1, 0, 'e'},
	{"generation",           1, 0, 'g'},
	{"traverse",             1, 0, 'v'},
	{"kmi-backend",          1, 0, '-'},
	{"capture-index",        1, 0, '+'},
	{"rollback"            , 0, 0, 'r'},
	{"no-rollback"         , 0, 0, 'n'},
	{"full-recovery"       , 0, 0, 'f'},
	{"deep-recovery"       , 0, 0, 'z'},
	{"list-rollback-points", 0, 0, 'l'},
	{"salvage-rollback-points", 0, 0, 0},
	{"full-index-info"     , 0, 0, 'm'},
	{"erase-history",        0, 0, 'j'},
	{"keep-history",         0, 0, 'k'},
	{"quiet",                0, 0, 'q'},
	{"verbose",              1, 0, '$'},
	{"help",                 0, 0, 'h'},
	{"version",				 0, 0, 'V' },
	{0, 0, 0, 0}
};

void show_usage(char *appname, struct config_file *config)
{
	ltfsresult(ACK0093I, appname); /* Usage: %s [options] filesys */
	fprintf(stderr, "\n");
	ltfsresult(ACK0094I); /* filesys   Device file for the tape drive */
	fprintf(stderr, "\n");
	ltfsresult(ACK0095I); /* Available options are: */
	ltfsresult(ACK0096I); /* -g, --generation */
	ltfsresult(ACK0097I); /* -r, --rollback */
	ltfsresult(ACK0098I); /* -n, --no-rollback */
	ltfsresult(ACK0099I, LTFS_LOSTANDFOUND_DIR); /* -f, --full-recovery */
	ltfsresult(ACK0110I); /* -z --deep-recovery */
	ltfsresult(ACK0100I); /* -l, --list-rollback-points */
	ltfsresult(ACK0111I); /* -m, --full-index-info */
	ltfsresult(ACK0109I); /* -v, --traverse */
	ltfsresult(ACK0101I); /* -j, --erase-history */
	ltfsresult(ACK0102I); /* -k, --keep-history */
	ltfsresult(ACK0103I); /* -q, --quiet */
	ltfsresult(ACK0120I); /* --verbose=<num> */
	ltfsresult(ACK0115I); /* -V --version */
	ltfsresult(ACK0105I); /* -h, --help */
	ltfsresult(ACK0106I, LTFS_CONFIG_FILE); /* -i, --config=<file> */
	ltfsresult(ACK0107I);                   /* -e, --backend=<name> */
	ltfsresult(ACK0112I);                   /*     --kmi-backend=<name> */
	ltfsresult(ACK0113I);                   /*     --capture-index */
	ltfsresult(ACK0116I);                   /*     --salvage-rollback-points */
	fprintf(stderr, "\n");
	plugin_usage(appname, "driver", config);
	fprintf(stderr, "\n");
	plugin_usage(appname, "kmi", config);
	fprintf(stderr, "\n");
}

int main(int argc, char **argv)
{
	struct ltfs_volume *vol;
	struct other_check_opts opt;
	int ret, log_level, syslog_level, i, cmd_args_len;
	char *endptr;
	char *lang, *cmd_args;
	const char *lang_fallback = NULL;
	const char *config_file = NULL;
	void *message_handle;

	int fuse_argc = argc;
	char **fuse_argv = calloc(fuse_argc, sizeof(char *));
	if (! fuse_argv) {
		return LTFSCK_OPERATIONAL_ERROR;
	}
	for (i = 0; i < fuse_argc; ++i) {
		fuse_argv[i] = strdup(argv[i]);
		if (! fuse_argv[i]) {
			return LTFSCK_OPERATIONAL_ERROR;
		}
	}
	struct fuse_args args = FUSE_ARGS_INIT(fuse_argc, fuse_argv);

	/* Check for LANG variable and set it to en_US.UTF-8 if it is unset. */
	lang = getenv("LANG");
	if (! lang) {
		/* Reported once the message catalog is loaded */
		lang_fallback = "en_US.UTF-8";
		ret = setenv("LANG", lang_fallback, 1);
		if (ret) {
			/* The message catalog cannot be loaded without a locale */
			fprintf(stderr, "ACK0119E Cannot set the LANG environment variable\n");
			return LTFSCK_OPERATIONAL_ERROR;
		}
	}

	/* Start up libltfs with the default logging level. */
#ifndef mingw_PLATFORM
	openlog("altfsck", LOG_PID, LOG_USER);
#endif
	ret = ltfs_init(LTFS_INFO, true, false);
	if (ret < 0) {
		ltfsmsg(ALC0001E, ret);
		return LTFSCK_OPERATIONAL_ERROR;
	}

	/*  Setup signal handler to terminate cleanly */
	ret = ltfs_set_signal_handlers();
	if (ret < 0) {
		ltfsmsg(ALC0012E);
		return LTFSCK_OPERATIONAL_ERROR;
	}

	/* Register messages with libltfs */
	ret = ltfsprintf_load_plugin("bin_altfsck", bin_altfsck_dat, &message_handle);
	if (ret < 0) {
		ltfsmsg(ALC0011E, ret);
		return LTFSCK_OPERATIONAL_ERROR;
	}

	/* Report the locale fallback, now that the messages are available */
	if (lang_fallback)
		ltfsmsg(ACK0118W, lang_fallback);

	/* Set up default format options and load the config file. */
	memset(&opt, 0, sizeof(struct other_check_opts));
	opt.verbose = -1;
	opt.op_mode = MODE_CHECK;
	opt.search_mode = SEARCH_NONE;
	opt.erase_history = false;
	opt.traverse_mode = TRAVERSE_BACKWARD;
	opt.salvage_points = false;

	/* Check for a config file path given on the command line */
	while (true) {
		int option_index = 0;
		int c = getopt_long(argc, argv, short_options, long_options, &option_index);
		if (c == -1)
			break;
		if (c == 'i') {
			config_file = strdup(optarg);
			break;
		}
	}

	/* Load configuration file */
	ret = config_file_load(config_file, &opt.config);
	if (ret < 0) {
		ltfsmsg(ALC0009E, ret);
		return LTFSCK_OPERATIONAL_ERROR;
	}

	/* Parse all command line arguments */
	optind = 1;
	int num_of_o = 0;
	while (true) {
		int option_index = 0;
		int c = getopt_long(argc, argv, short_options,
			long_options, &option_index);
		if (c == -1)
			break;

		switch (c) {
			case 0:
				if (!strcmp(long_options[option_index].name, "salvage-rollback-points")) {
					opt.op_mode = MODE_LIST_POINT;
					opt.salvage_points = true;
				}
				break;
			case 'i':
				break;
			case 'e':
				opt.backend_path = strdup(optarg);
				break;
			case 'g':
				if(opt.op_mode == MODE_CHECK)
					opt.op_mode = MODE_VERIFY;
				opt.search_mode = SEARCH_BY_GEN;
				opt.str_gen = strdup(optarg);
				break;
			case 'v':
				if ( strcmp(optarg, "forward") == 0)
					opt.traverse_mode = TRAVERSE_FORWARD;
				else if ( strcmp(optarg, "backward") == 0)
					opt.traverse_mode = TRAVERSE_BACKWARD;
				else
					opt.traverse_mode = TRAVERSE_UNKNOWN;
				break;
			case '-':
				opt.kmi_backend_name = strdup(optarg);
				break;
			case '+':
				opt.op_mode = MODE_LIST_POINT;
				opt.capture_dir = strdup(optarg);
				break;
			case 'r':
				opt.op_mode = MODE_ROLLBACK;
				break;
			case 'n':
				opt.op_mode = MODE_VERIFY;
				break;
			case 'f':
				opt.recover_blocks = true;
				break;
			case 'z':
				opt.deep_recovery  = true;
				break;
			case 'l':
				opt.op_mode = MODE_LIST_POINT;
				break;
			case 'm':
				opt.full_index_info = true;
				break;
			case 'j':
				opt.erase_history = true;
				break;
			case 'k':
				opt.erase_history = false;
				break;
			case 'q':
				opt.quiet = true;
				break;
			case '$':
				opt.verbose = (int)strtol(optarg, &endptr, 10);
				if (*optarg == '\0' || *endptr != '\0' || opt.verbose < 0) {
					ltfsmsg(ACK0121E, optarg);
					show_usage(argv[0], opt.config);
					return LTFSCK_USAGE_SYNTAX_ERROR;
				}
				break;
			case 'h':
				show_usage(argv[0], opt.config);
				return 0;
			case 'o':
				/* ignore -o here to parse them by fuse */
				++num_of_o;
				break;
			case 'V':
				ltfsresult(ACK0085I, "altfsck", PACKAGE_VERSION);
				ltfsresult(ACK0085I, "LTFS Format Specification", LTFS_INDEX_VERSION_STR);
				return 0;
			case '?':
			default:
				show_usage(argv[0], opt.config);
				return LTFSCK_USAGE_SYNTAX_ERROR;
		}
	}

	/* Pick up default backend if one wasn't specified before */
	if (! opt.backend_path) {
		const char *default_backend = config_file_get_default_plugin("tape", opt.config);
		if (! default_backend) {
			ltfsmsg(ALC0010E);
			return LTFSCK_OPERATIONAL_ERROR;
		}
		opt.backend_path = strdup(default_backend);
	}
	if (! opt.kmi_backend_name) {
		const char *default_backend = config_file_get_default_plugin("kmi", opt.config);
		if (default_backend)
			opt.kmi_backend_name = strdup(default_backend);
		else
			opt.kmi_backend_name = strdup("none");
	}
	if (opt.kmi_backend_name && strcmp(opt.kmi_backend_name, "none") == 0)
		opt.kmi_backend_name = NULL;

	/* Set the logging level: --verbose=<syslog level> * 100 + <stderr level>. Without a
	 * syslog level, syslog gets what stderr gets, up to informational messages */
	if (opt.quiet && opt.verbose >= 0) {
		ltfsmsg(ACK0117E);
		show_usage(argv[0], opt.config);
		return LTFSCK_OPERATIONAL_ERROR;
	} else if (opt.quiet) {
		log_level = LTFS_WARN;
		syslog_level = LTFS_WARN;
	} else if (opt.verbose >= 100) {
		syslog_level = opt.verbose / 100;
		log_level = opt.verbose % 100;
	} else if (opt.verbose >= 0) {
		log_level = opt.verbose;
		syslog_level = opt.verbose < LTFS_INFO ? opt.verbose : LTFS_INFO;
	} else {
		log_level = LTFS_INFO;
		syslog_level = LTFS_INFO;
	}

	ltfs_set_log_level(log_level);
	ltfs_set_syslog_level(syslog_level);

	/* Starting altfsck */
	ltfsmsg(ACK0001I, PACKAGE_NAME, PACKAGE_VERSION, log_level);

	/* Show command line arguments */
	for (i = 0, cmd_args_len = 0 ; i < argc; i++) {
		cmd_args_len += strlen(argv[i]) + 1;
	}
	cmd_args = calloc(1, cmd_args_len + 1);
	if (!cmd_args) {
		/* Memory allocation failed */
		ltfsmsg(ALC0002E, "altfsck (arguments)");
		return LTFSCK_OPERATIONAL_ERROR;
	}
	strcat(cmd_args, argv[0]);
	for (i = 1; i < argc; i++) {
		strcat(cmd_args, " ");
		strcat(cmd_args, argv[i]);
	}
	ltfsmsg(ACK0066I, cmd_args);
	free(cmd_args);

	/* Show build time information */
	ltfsmsg(ACK0067I, BUILD_SYS_FOR);
	ltfsmsg(ACK0068I, BUILD_SYS_GCC);

	/* Show run time information */
	show_runtime_system_info();

	/* Actually altfsck logic starts here */
	ret = ltfs_volume_alloc("altfsck", &vol);
	if (ret < 0) {
		ltfsmsg(ACK0002E);
		return LTFSCK_OPERATIONAL_ERROR;
	}

	if(argv[optind + num_of_o])
		opt.devname = strdup(argv[optind + num_of_o]);

	opt.prg_name = strdup(argv[0]);

	if (_ltfsck_validate_options(&opt)) {
		ltfsmsg(ACK0003E);
		show_usage(argv[0], opt.config);
		return LTFSCK_USAGE_SYNTAX_ERROR;
	}

	ret = ltfs_fs_init();
	if (ret)
		return LTFSCK_OPERATIONAL_ERROR;

	ret = ltfsck(vol, &opt, &args);

	free(opt.prg_name);
	free(opt.backend_path);
	free(opt.kmi_backend_name);
	free(opt.devname);
	config_file_free(opt.config);
	ltfsprintf_unload_plugin(message_handle);
	ltfs_finish();
	return ret;
}

int ltfsck(struct ltfs_volume *vol, struct other_check_opts *opt, void *args)
{
	int ret, ret_close;
	struct libltfs_plugin backend; /* tape driver backend */
	struct libltfs_plugin kmi; /* key manager interface backend */

	/* load the backend, open the tape device, and load a tape */
	ret = plugin_load(&backend, "tape", opt->backend_path, opt->config);
	if (ret < 0) {
		ltfsmsg(ACK0009E, opt->backend_path, ret);
		return LTFSCK_OPERATIONAL_ERROR;
	}
	if (opt->kmi_backend_name) {
		ret = plugin_load(&kmi, "kmi", opt->kmi_backend_name, opt->config);
		if (ret < 0) {
			ltfsmsg(ACK0079E, opt->kmi_backend_name);
			return LTFSCK_OPERATIONAL_ERROR;
		}
	}

	ret = LTFSCK_OPERATIONAL_ERROR;
	if (ltfs_device_open(opt->devname, backend.ops, vol) < 0) {
		ltfsmsg(ACK0010E, opt->devname);
		goto out_unload_backend;
	}
	ret = ltfs_parse_tape_backend_opts(args, vol);
	if (ret < 0) {
		ltfsmsg(ACK0083E);
		goto out_unload_backend;
	}
	if (opt->kmi_backend_name) {
		ret = kmi_init(&kmi, vol);
		if (ret < 0) {
			ltfsmsg(ACK0081E, opt->devname, ret);
			goto out_unload_backend;
		}

		ret = ltfs_parse_kmi_backend_opts(args, vol);
		if (ret < 0) {
			ltfsmsg(ACK0082E);
			goto out_unload_backend;
		}

		ret = tape_clear_key(vol->device, vol->kmi_handle);
		if (ret < 0)
			goto out_unload_backend;
	}
	{
		int i = 0;
		struct fuse_args *a = args;

		for (i = 0; i < a->argc && a->argv[i]; ++i) {
			if (!strcmp(a->argv[i], "-o")) {
				ltfsmsg(ACK0084E, a->argv[i], a->argv[i + 1] ? a->argv[i + 1] : "");
				ret = LTFSCK_USAGE_SYNTAX_ERROR;
				goto out_unload_backend;
			}
		}
	}
	vol->append_only_mode = false;
	vol->set_pew = false;

	ltfs_load_tape(vol);
	ret = ltfs_wait_device_ready(vol);
	if (ret < 0) {
		ltfsmsg(ACK0070E, opt->devname);
		goto out_close;
	}

	if (ltfs_setup_device(vol)) {
		ltfsmsg(ACK0070E, opt->devname);
		goto out_close;
	}

	switch (opt->op_mode) {
	case MODE_CHECK:
		ltfsmsg(ACK0011I, opt->devname);
		opt->full_index_info = false;
		ret = check_ltfs_volume(vol, opt);
		break;
	case MODE_ROLLBACK:
		ltfsmsg(ACK0012I, opt->devname);
		opt->full_index_info = false;
		switch(opt->search_mode) {
		case SEARCH_BY_GEN:
			ret = rollback(vol, opt);
			break;
		default:
			ltfsmsg(ACK0013E);
			ret = LTFSCK_USAGE_SYNTAX_ERROR;
			break;
		}
		break;
	case MODE_VERIFY:
		ltfsmsg(ACK0014I, opt->devname);
		opt->full_index_info = false;
		switch(opt->search_mode) {
		case SEARCH_BY_GEN:
			ret = rollback(vol, opt);
			if (ret == LTFSCK_CORRECTED)
				ret = LTFSCK_NO_ERRORS;
			break;
		default:
			ltfsmsg(ACK0013E);
			show_usage(opt->prg_name, opt->config);
			ret = LTFSCK_USAGE_SYNTAX_ERROR;
			break;
		}
		break;
	case MODE_LIST_POINT:
		ltfsmsg(ACK0015I, opt->devname);
		ret = list_rollback_points(vol, opt);
		break;
	default:
		ltfsmsg(ACK0016E);
		ret = LTFSCK_USAGE_SYNTAX_ERROR;
		break;
	}

	/* close the tape device and unload the backend */
out_close:
	ltfs_device_close(vol);
	ltfs_volume_free(&vol);
	ltfs_unset_signal_handlers();
out_unload_backend:
	ret_close = plugin_unload(&backend);
	if (ret == 0 && ret_close < 0) {
		ltfsmsg(ACK0017W, ret_close);
		ret = LTFSCK_OPERATIONAL_ERROR;
	}
	if (opt->kmi_backend_name) {
		ret_close = plugin_unload(&kmi);
		if (ret == 0 && ret_close < 0) {
			ltfsmsg(ACK0080W);
			ret = LTFSCK_OPERATIONAL_ERROR;
		}
	}

	return ret;
}

void _print_index_header(bool full_info)
{
#ifdef mingw_PLATFORM
	printf("Time zone: %s\n", get_local_timezone());
	printf("Generation: Date       Time                        SelfPtr->BackPtr (Part, Pos)\n");
	if (strcmp(get_local_timezone(), TIMEZONE_UTC) != 0) {
	printf("           (UTC Date   UTC Time)                                               \n");
	}
#else
	printf("Generation: Date       Time               Zone     SelfPtr->BackPtr (Part, Pos)\n");
	printf("           (UTC Date   UTC Time           UTC)                                 \n");
#endif
	if(full_info) {
	printf("            LTFS Format Version, Creator\n");
	printf("            Volume name\n");
	printf("            Placement Policy: [Overwrite] size_threshold pattern\n");
	}
	printf("            Commit Message                                                     \n");
	printf("-------------------------------------------------------------------------------\n");
}

void _print_index(struct ltfs_volume *vol, struct ltfs_index_info *list, struct other_check_opts *opt)
{
	struct tm *t_st;
	int i;

	if(!opt)
		return;

	t_st = get_localtime(&list->mod_time.tv_sec);

	if (list->generation == (unsigned int)-1){
		printf("%s: %04d-%02d-%02d %02d:%02d:%02d.%09ld %s      (%d, %"PRIu64")->(\?\?, \?\?)\n",
			   " WRONG VER", 0, 0, 0,
			   0, 0, 0, (unsigned long) 0, "---",
			   ltfs_part_id2num(list->selfptr.partition, vol), list->selfptr.block);
	} else if(list->backptr.partition == 0 &&
		list->backptr.block == 0) {
		printf("%10d: %04d-%02d-%02d %02d:%02d:%02d.%09ld %s      (%d, %"PRIu64") <<Initial Index>>\n",
			   list->generation, t_st->tm_year+1900, t_st->tm_mon+1, t_st->tm_mday,
#ifdef mingw_PLATFORM
			   t_st->tm_hour, t_st->tm_min, t_st->tm_sec, list->mod_time.tv_nsec, "   ",
#else
			   t_st->tm_hour, t_st->tm_min, t_st->tm_sec, list->mod_time.tv_nsec, t_st->tm_zone,
#endif
			   ltfs_part_id2num(list->selfptr.partition, vol), list->selfptr.block);
	} else {
		printf("%10d: %04d-%02d-%02d %02d:%02d:%02d.%09ld %s      (%d, %"PRIu64")->(%d, %"PRIu64")\n",
			   list->generation, t_st->tm_year+1900, t_st->tm_mon+1, t_st->tm_mday,
#ifdef mingw_PLATFORM
			   t_st->tm_hour, t_st->tm_min, t_st->tm_sec, list->mod_time.tv_nsec, "   ",
#else
			   t_st->tm_hour, t_st->tm_min, t_st->tm_sec, list->mod_time.tv_nsec, t_st->tm_zone,
#endif
			   ltfs_part_id2num(list->selfptr.partition, vol), list->selfptr.block,
			   ltfs_part_id2num(list->backptr.partition, vol), list->backptr.block);
	}

	/* Print UTC time */
	if (list->generation == (unsigned int)-1) {
		printf("           (%04d-%02d-%02d %02d:%02d:%02d.%09ld %s)\n",
			   0, 0, 0,
			   0, 0, 0, (unsigned long) 0, "---");
#ifdef mingw_PLATFORM
	} else if(strcmp(get_local_timezone(), TIMEZONE_UTC) != 0) {
		t_st = get_gmtime(&list->mod_time.tv_sec);
		printf("           (%04d-%02d-%02d %02d:%02d:%02d.%09ld)\n",
			   t_st->tm_year+1900, t_st->tm_mon+1, t_st->tm_mday,
			   t_st->tm_hour, t_st->tm_min, t_st->tm_sec, list->mod_time.tv_nsec);
#else
	}else if(strcmp(t_st->tm_zone, "UTC") != 0) {
		const char *tz = getenv("TZ");
		setenv("TZ", "", 1);
		tzset();
		t_st = get_localtime(&list->mod_time.tv_sec);
		printf("           (%04d-%02d-%02d %02d:%02d:%02d.%09ld %s)\n",
			   t_st->tm_year+1900, t_st->tm_mon+1, t_st->tm_mday,
			   t_st->tm_hour, t_st->tm_min, t_st->tm_sec, list->mod_time.tv_nsec, t_st->tm_zone);
		if(tz)
			setenv("TZ", tz, 1);
		else
			unsetenv("TZ");
		tzset();
#endif
	}

	if (opt->full_index_info) {
		printf("            %d.%d.%d, \"%s\"\n",
			   list->version / 10000, (list->version / 100) % 100, list->version % 100,
			   list->creator);

		if(list->volume_name)
			printf("            %s\n", list->volume_name);
		else
			printf("            No Volume Name\n");

		if(list->criteria && list->criteria->have_criteria) {
			printf("            [%s] ", list->criteria_allow_update ? "  Allowed  " : "Not allowed");
			printf("%llu ", (long long unsigned int)list->criteria->max_filesize_criteria);

			if(list->criteria->glob_patterns) {
				i = 0;
				while(1) {
					if(list->criteria->glob_patterns[i].name == NULL)
						break;
					printf("%s ", list->criteria->glob_patterns[i].name);
					i++;
				}
			}
			printf("\n");
		} else
			printf("            No criteria\n");
	}

	if(list->commit_message)
		printf("           %s\n", list->commit_message);
	else
		printf("            No commit message\n");

	return;
}

void print_index_array(struct ltfs_volume *vol, struct ltfs_index_info *list, void *opt)
{
	struct ltfs_index_info *cur;

	cur = list;
	_print_index_header(false);

	while (cur) {
		_print_index(vol, cur, opt);
		cur = cur->next;
	}

	return;
}

void print_volume_info(struct ltfs_volume *vol)
{
	struct ltfs_timespec format_time;
	struct tm *t_st;

	ltfsmsg(ACK0020I);
	ltfsmsg(ACK0021I, ltfs_get_barcode(vol));
	ltfsmsg(ACK0022I, ltfs_get_volume_uuid(vol));

	format_time = ltfs_get_format_time(vol);
	t_st = get_localtime(&(format_time.tv_sec));
	ltfsmsg(ACK0023I,
			t_st->tm_year+1900, t_st->tm_mon+1, t_st->tm_mday,
			t_st->tm_hour, t_st->tm_min, t_st->tm_sec, format_time.tv_nsec,
			t_st->tm_zone);

	ltfsmsg(ACK0024I, ltfs_get_blocksize(vol));
	ltfsmsg(ACK0025I, ltfs_get_compression(vol) ? "Enabled" : "Disabled");
	ltfsmsg(ACK0026I,
			   ltfs_ip_id(vol), ltfs_part_id2num(ltfs_ip_id(vol), vol));
	ltfsmsg(ACK0027I,
			   ltfs_dp_id(vol), ltfs_part_id2num(ltfs_dp_id(vol), vol));
	if (ltfs_log_level >= LTFS_INFO)
		fprintf(stderr, "\n");

	return;
}

void print_criteria_info(struct ltfs_volume *vol)
{
	int i;
	bool update = ltfs_get_criteria_allow_update(vol);
	const struct index_criteria *ic = ltfs_get_index_criteria(vol);

	if(ic->have_criteria) {
		ltfsmsg(ACK0028I);
		ltfsmsg(ACK0029I,
			(unsigned long long)ic->max_filesize_criteria);

		if(ic->glob_patterns) {
			i = 0;
			while(1) {
				if(ic->glob_patterns[i].name == NULL)
					break;
				ltfsmsg(ACK0030I, ic->glob_patterns[i].name);
				i++;
			}
		}

		ltfsmsg(ACK0031I, update ? "Allowed" : "Not allowed");
		if (ltfs_log_level >= LTFS_INFO)
			fprintf(stderr, "\n");
	}

	return;
}

/*
 * What the operations of libaltfs (libltfs/ltfs_check.c) tell while they run. They print
 * nothing themselves: this is where the tables and the messages of the command come from.
 */
static void _step(enum ltfs_check_step step, struct ltfs_volume *vol, const void *detail, void *priv)
{
	struct other_check_opts *opt = priv;

	switch (step) {
	case LTFS_CHECK_STEP_LABELS_READ:
		/* Print label Information */
		print_volume_info(vol);
		break;
	case LTFS_CHECK_STEP_LOCKED:
		ltfsmsg(ACK0088I, *(const int *)detail);
		break;
	case LTFS_CHECK_STEP_MOUNTED:
		print_criteria_info(vol);
		break;
	case LTFS_CHECK_STEP_EOD_MISSING:
		ltfsmsg(ACK0073W);
		break;
	case LTFS_CHECK_STEP_POINTS_BEGIN:
		/* Print header */
		_print_index_header(opt->full_index_info);
		break;
	case LTFS_CHECK_STEP_POINT:
		_print_index(vol, (struct ltfs_index_info *)detail, opt);
		break;
	case LTFS_CHECK_STEP_WRONG_VERSION:
		ltfsmsg(ACK0075E);
		ltfsmsg(ACK0076E);
		break;
	case LTFS_CHECK_STEP_SAVE_CURRENT:
		ltfsmsg(ACK0060I);
		break;
	case LTFS_CHECK_STEP_TARGET:
		ltfsmsg(ACK0048I);
		print_index_array(vol, (struct ltfs_index_info *)detail, opt);
		break;
	case LTFS_CHECK_STEP_FROM_IP:
		/* Recover from an index on index partition */
		ltfsmsg(ACK0042I);
		break;
	case LTFS_CHECK_STEP_FROM_DP:
		/* Recover from an index on data partition */
		ltfsmsg(ACK0046I);
		break;
	}
}

/* The part of the options that libaltfs works with */
static void _check_opts(struct ltfs_check_opts *c, struct other_check_opts *opt)
{
	memset(c, 0, sizeof(*c));
	c->deep_recovery  = opt->deep_recovery;
	c->recover_blocks = opt->recover_blocks;
	c->generation     = opt->point_gen;
	c->erase_history  = opt->erase_history;
	c->dry_run        = (opt->op_mode != MODE_ROLLBACK);
	c->traverse_mode  = opt->traverse_mode;
	c->salvage_points = opt->salvage_points;
	c->capture_dir    = opt->capture_dir;
	c->step           = _step;
	c->priv           = opt;
}

static int _num_of_index(struct ltfs_index_info *index)
{
	int num = 0;

	for (; index; index = index->next)
		++num;
	return num;
}

int check_ltfs_volume(struct ltfs_volume *vol, struct other_check_opts *opt)
{
	struct ltfs_check_opts c;
	struct ltfs_check_result r;
	int ret;

	_check_opts(&c, opt);
	memset(&r, 0, sizeof(r));
	ret = ltfs_check_volume(&c, &r, vol);

	switch (r.stage) {
	case LTFS_CHECK_DONE:
		ltfsmsg(ACK0019I);
		/* Corrected only when the check wrote to the medium (an index, a recovered EOD) */
		ret = (r.verdict == LTFS_CHECK_CORRECTED) ? LTFSCK_CORRECTED : LTFSCK_NO_ERRORS;
		break;
	case LTFS_CHECK_LABELS:
		ltfsmsg(ACK0058E, LTFSCK_OPERATIONAL_ERROR);
		ret = LTFSCK_UNCORRECTED;
		break;
	case LTFS_CHECK_WORM_STATUS:
		ret = LTFSCK_OPERATIONAL_ERROR;
		break;
	case LTFS_CHECK_WORM:
		ltfsmsg(ACK0086E, "Deep Recovery");
		ret = LTFSCK_USAGE_SYNTAX_ERROR;
		break;
	case LTFS_CHECK_EOD_RECOVERY:
		ltfsmsg(ACK0069E, ret);
		ret = LTFSCK_UNCORRECTED;
		break;
	default: /* LTFS_CHECK_MOUNT */
		if(ret == -LTFS_BOTH_EOD_MISSING && opt->deep_recovery) {
			/* CM corrupted? try -o force_mount_no_eod */
			ltfsmsg(ACK0071E);
			ltfsmsg(ACK0072E);
		} else if (ret == -LTFS_UNSUPPORTED_INDEX_VERSION) {
			ltfsmsg(ACK0077E);
			ltfsmsg(ACK0078E);
		} else /* Could not mount. Please format (mkaltfs) or check (altfsck). */
			ltfsmsg(ACK0018E);
		ret = LTFSCK_UNCORRECTED;
		break;
	}

	ltfs_check_result_free(&r);
	return ret;
}

int rollback(struct ltfs_volume *vol, struct other_check_opts *opt)
{
	struct ltfs_check_opts c;
	struct ltfs_check_result r;
	int ret;

	_check_opts(&c, opt);
	memset(&r, 0, sizeof(r));
	ret = ltfs_rollback(&c, &r, vol);

	switch (r.stage) {
	case LTFS_CHECK_DONE:
		if (r.current) {
			/* Cartridge is concistent and genaration is latest. No operation is needed */
			ltfsmsg(ACK0047I);
			ret = LTFSCK_NO_ERRORS;
		} else {
			ltfsmsg(ACK0064I);
			ret = LTFSCK_CORRECTED;
		}
		break;
	case LTFS_CHECK_LABELS:
		ltfsmsg(ACK0050E, LTFSCK_OPERATIONAL_ERROR);
		ret = LTFSCK_OPERATIONAL_ERROR;
		break;
	case LTFS_CHECK_WORM:
		ltfsmsg(ACK0086E, "Rollback");
		ret = LTFSCK_USAGE_SYNTAX_ERROR;
		break;
	case LTFS_CHECK_MOUNT:
		if(ret == -LTFS_BOTH_EOD_MISSING)
			ltfsmsg(ACK0074E);
		else
			ltfsmsg(ACK0065E);
		ret = LTFSCK_UNCORRECTED;
		break;
	case LTFS_CHECK_FIND_IP:
		/* The code of libaltfs is what the command returns here, as it always did */
		ltfsmsg(ACK0051E, ret);
		break;
	case LTFS_CHECK_FIND_DP:
		ltfsmsg(ACK0052E, ret);
		ret = LTFSCK_OPERATIONAL_ERROR;
		break;
	case LTFS_CHECK_READONLY:
		ltfsmsg(ACK0041E);
		ret = LTFSCK_OPERATIONAL_ERROR;
		break;
	case LTFS_CHECK_NO_POINT:
		ltfsmsg(ACK0053E);
		ret = LTFSCK_OPERATIONAL_ERROR;
		break;
	case LTFS_CHECK_MANY_POINTS:
		ltfsmsg(ACK0049E, _num_of_index(r.point));
		print_index_array(vol, r.point, opt);
		ret = LTFSCK_OPERATIONAL_ERROR;
		break;
	case LTFS_CHECK_APPEND_POSITION:
		ltfsmsg(ACK0057E, ret);
		ret = LTFSCK_OPERATIONAL_ERROR;
		break;
	case LTFS_CHECK_BAD_POINT:
		ltfsmsg(ACK0045E, r.point->selfptr.partition);
		ret = LTFSCK_OPERATIONAL_ERROR;
		break;
	case LTFS_CHECK_REMOUNT:
		ltfsmsg(ACK0018E);
		ret = LTFSCK_UNCORRECTED;
		break;
	default: /* LTFS_CHECK_WORM_STATUS, LTFS_CHECK_ROLLBACK_DP, LTFS_CHECK_ROLLBACK_IP */
		ret = LTFSCK_OPERATIONAL_ERROR;
		break;
	}

	ltfs_check_result_free(&r);
	return ret;
}

int list_rollback_points(struct ltfs_volume *vol, struct other_check_opts *opt)
{
	struct ltfs_check_opts c;
	struct ltfs_check_result r;
	int ret;

	_check_opts(&c, opt);
	memset(&r, 0, sizeof(r));
	ret = ltfs_list_rollback_points(&c, &r, vol);

	switch (r.stage) {
	case LTFS_CHECK_DONE:
		ret = LTFSCK_NO_ERRORS;
		break;
	case LTFS_CHECK_LABELS:
		ltfsmsg(ACK0054E, LTFSCK_OPERATIONAL_ERROR);
		ret = LTFSCK_OPERATIONAL_ERROR;
		break;
	case LTFS_CHECK_MOUNT:
		ltfsmsg(ACK0065E);
		ret = LTFSCK_UNCORRECTED;
		break;
	case LTFS_CHECK_WORM:
		ltfsmsg(ACK0086E, "Salvage Rollback Points");
		ret = LTFSCK_USAGE_SYNTAX_ERROR;
		break;
	case LTFS_CHECK_EOD_PRESENT:
		ltfsmsg(ACK0087E);
		ret = LTFSCK_USAGE_SYNTAX_ERROR;
		break;
	case LTFS_CHECK_CAPTURE:
		ret = 1;
		break;
	case LTFS_CHECK_TRAVERSE_IP:
		/* The code of libaltfs is what the command returns here, as it always did */
		ltfsmsg(ACK0055E, ret);
		break;
	default: /* LTFS_CHECK_TRAVERSE_DP */
		ltfsmsg(ACK0056E, ret);
		break;
	}

	ltfs_check_result_free(&r);
	return ret;
}

int _ltfsck_validate_options(struct other_check_opts *opt)
{
	if(opt->op_mode == MODE_VERIFY || opt->op_mode == MODE_ROLLBACK) {
		if (!opt->str_gen) {
			ltfsmsg(ACK0004E);
			return LTFSCK_USAGE_SYNTAX_ERROR;
		}

		if (opt->search_mode == SEARCH_BY_GEN) {
			if (!opt->str_gen) {
				ltfsmsg(ACK0005E);
				return LTFSCK_USAGE_SYNTAX_ERROR;
			} else {
				char *invalid_start;
				errno = 0;
				opt->point_gen = strtoul(opt->str_gen, &invalid_start, 0);
				if( (*invalid_start == '\0') && opt->str_gen )
					ltfsmsg(ACK0007I, opt->point_gen);
				else {
					ltfsmsg(ACK0006E, opt->str_gen);
					return LTFSCK_USAGE_SYNTAX_ERROR;
				}
			}
		}
	}

	if (opt->traverse_mode != TRAVERSE_FORWARD && opt->traverse_mode != TRAVERSE_BACKWARD) {
		ltfsmsg(ACK0063E);
		return LTFSCK_USAGE_SYNTAX_ERROR;
	}

	if(opt->op_mode == MODE_LIST_POINT) {
		if ( opt->traverse_mode == TRAVERSE_FORWARD )
			ltfsmsg(ACK0061I);
		else if (opt->traverse_mode == TRAVERSE_BACKWARD)
			ltfsmsg(ACK0062I);

		if (opt->capture_dir && opt->search_mode == SEARCH_BY_GEN) {
			if (!opt->str_gen) {
				ltfsmsg(ACK0005E);
				return LTFSCK_USAGE_SYNTAX_ERROR;
			} else {
				char *invalid_start;
				errno = 0;
				opt->point_gen = strtoul(opt->str_gen, &invalid_start, 0);
				if( (*invalid_start == '\0') && opt->str_gen )
					ltfsmsg(ACK0007I, opt->point_gen);
				else {
					ltfsmsg(ACK0006E, opt->str_gen);
					return LTFSCK_USAGE_SYNTAX_ERROR;
				}
				opt->op_mode = MODE_VERIFY;
			}
		}

	}

	if (!opt->devname) {
		ltfsmsg(ACK0008E);
		return LTFSCK_USAGE_SYNTAX_ERROR;
	}

	return 0;
}
