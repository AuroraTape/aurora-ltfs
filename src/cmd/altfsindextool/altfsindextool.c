/*
**
**  OA_Copyright_BEGIN
**
**
**  Copyright 2010, 2020 IBM Corp. All rights reserved.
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
** FILE NAME:       utils/ltfsindextool.c
**
** DESCRIPTION:     The low level index tool
**
** AUTHORS:         Atsushi Abe
**                  piste.2750@gmail.com
**
*************************************************************************************
*/

#ifdef mingw_PLATFORM
#include "libltfs/arch/win/win_util.h"
#else
#include <syslog.h>
#endif /* mingw_PLATFORM */

#include <getopt.h>
#include "libltfs/ltfs_fuse_version.h"
#include <fuse.h>

#include "libltfs/ltfs.h"
#include "libltfs/xml_libltfs.h"
#include "libltfs/plugin.h"
#include "libltfs/kmi.h"
#include "libltfs/tape.h"

#ifdef __APPLE__
#include "libltfs/arch/osx/osx_string.h"
#endif

#ifdef mingw_PLATFORM
char *bin_altfsindextool_dat;
#else
extern char bin_altfsindextool_dat[];
#endif

typedef enum {
	OP_CHECK,
	OP_CAPTURE,
} operation_mode_t;

struct indextool_opts {
	operation_mode_t mode;      /**< Operation mode */
	char *filename;             /**< Index filename to check in check mode */
	char *devname;              /**< Device name to capture index in capture mode */
	int  partition;             /**< partition to operate */
	uint64_t start_pos;         /**< start position */
	char *out_dir;              /**< Output dir for captured indexes */
	unsigned long blocksize;    /**< Nominal tape block size */
	bool blocksize_given;       /**< Was the block size given with -b? */
	struct config_file *config; /**< Configuration data read from the global LTFS config file */
	char *backend_path;         /**< Path to tape backend shared library */
	char *kmi_backend_name;     /**< Name or path to the key manager interface backend library */
	bool quiet;                 /**< Quiet mode indicator */
	int  verbose;               /**< --verbose=<level>, -1 when not given */
};

/* Command line options */
#define PART_BOTH  (-1)
#define START_POS  (5)
#define OUTPUT_DIR "."
#define INDEX_KEY  "<ltfsindex"

static const char *short_options = "i:e:d:p:s:o:b:qhV";
static struct option long_options[] = {
	{"config",          1, 0, 'i'},
	{"backend",         1, 0, 'e'},
	{"device",          1, 0, 'd'},
	{"partition",       1, 0, 'p'},
	{"start-pos",       1, 0, 's'},
	{"output-dir",      1, 0, '^'},
	{"blocksize",       1, 0, 'b'},
	{"kmi-backend",     1, 0, '-'},
	{"quiet",           0, 0, 'q'},
	{"verbose",         1, 0, '$'},
	{"help",            0, 0, 'h'},
	{"version",			0, 0, 'V'},
	{0, 0, 0, 0}
};

/* Private functions */
static inline int _open_output_file(tape_partition_t   part,
									tape_block_t       start_pos,
									char               *base_path)
{
	int ret;
	char *fname = NULL;

	ret = asprintf(&fname, "%s/ltfs-index-%u-%llu.xml", base_path,
				   (unsigned int) part, (unsigned long long)start_pos);
	if (ret < 0) {
		ltfsmsg(AIX0033E);
		return -1;
	}

	ltfsmsg(AIX0048I, fname);
	ret = open(fname, O_WRONLY | O_CREAT | O_TRUNC, 0666);
	if (ret < 0) {
		ltfsmsg(AIX0034E, fname, errno);
	}

	free(fname);

	return ret;
}

static inline void _close_output_file(int fd)
{
	fsync(fd);
	close(fd);
}

/** Capture indexes on the partition.
 *
 */
static int ltfs_capture_index_raw(tape_partition_t   part,
								  tape_block_t       start_pos,
								  int                blocksize,
								  char               *base_path,
								  struct ltfs_volume *vol)
{
	int ret = 0, fd = -1;
	ssize_t nread, nwrite, index_len = 0;
	struct tc_position pos;
	char *buf = NULL, *key = NULL;

	pos.partition = part;
	pos.block = start_pos;

	buf = malloc(blocksize);
	if (!buf) {
		ltfsmsg(AIX0017E);
		return -LTFS_NO_MEMORY;
	}

	ret = tape_seek(vol->device, &pos);
	if (ret < 0) {
		ltfsmsg(AIX0018E, (unsigned int)part, (unsigned long long)start_pos, ret);
		return ret;
	}

	while (ret == 0) {
		index_len = 0;

		ret = tape_get_position(vol->device, &pos);
		if (ret < 0) {
			ltfsmsg(AIX0019E, ret);
			break;
		}

		nread = tape_read(vol->device, buf, blocksize, true, vol->kmi_handle);
		if (nread < 0) {
			ltfsmsg(AIX0020E,
					(unsigned int)pos.partition, (unsigned long long)pos.block, nread);
			ret = nread;
			break;
		}
		pos.block++;

		key = memmem(buf, nread, INDEX_KEY, strlen(INDEX_KEY));
		if (key) {
			ltfsmsg(AIX0030I,
					(unsigned int)pos.partition, (unsigned long long)(pos.block - 1));

			fd = _open_output_file(pos.partition, pos.block - 1, base_path);
			if (fd == -1) {
				/* Open failure*/
				return -LTFS_CACHE_IO;
			}

			nwrite = write(fd, buf, nread);
			if (nwrite == nread) {
				index_len += nread;
			} else {
				ltfsmsg(AIX0037E, nwrite, errno);
				_close_output_file(fd);
				return -LTFS_CACHE_IO;
			}

			while (true) {
				nread = tape_read(vol->device, buf, blocksize, true, vol->kmi_handle);
				if (nread == -EDEV_EOD_DETECTED) {
					ret = nread;
					ltfsmsg(AIX0039E,
							(unsigned int)pos.partition,
							(unsigned long long)(pos.block));
					ltfsmsg(AIX0040I, (unsigned long long)index_len);
					break;
				}

				if (nread > 0) {
					/* Write a block to the file */
					nwrite = write(fd, buf, nread);
					if (nwrite == nread) {
						index_len += nread;
					} else {
						ltfsmsg(AIX0037E, nwrite, errno);
						_close_output_file(fd);
						return -LTFS_CACHE_IO;
					}
					pos.block++;
				} else if (!nread) {
					/* Detect a FM (the end of the index), do nothing */
					ltfsmsg(AIX0038I,
							(unsigned int)pos.partition,
							(unsigned long long)(pos.block));
					ltfsmsg(AIX0040I, (unsigned long long)index_len);
					break;
				} else {
					ltfsmsg(AIX0020E,
							(unsigned int)pos.partition, (unsigned long long)pos.block, nread);
					ret = nread;
					break;
				}
			}

			_close_output_file(fd);
		} else {
			/* seek to next FM */
			ltfsmsg(AIX0031I,
					(unsigned int)pos.partition,
					(unsigned long long)(pos.block - 1),
					(int)0);

			/* Do nothig at (nread == 0) because tape hits a FM */
			if (nread > 0) {
				ret = tape_spacefm(vol->device, 1);
				if (ret < 0) {
					ltfsmsg(AIX0032E, (unsigned int)part, (unsigned long long)start_pos, ret);
					break;
				}
			}
		}
	}

	if (ret == -EDEV_EOD_DETECTED) {
		ret = tape_get_position(vol->device, &pos);
		if (!ret) {
			ltfsmsg(AIX0035I,(unsigned int)pos.partition, (unsigned long long)pos.block);
		} else {
			ltfsmsg(AIX0036I, ret);
		}
		ret = 0;
	}

	if (buf)
		free(buf);

	return ret;
}

static int _capture(struct indextool_opts *opt, struct ltfs_volume *vol)
{
	int r, ret = 0;
	tape_partition_t p;

	if (opt->partition == PART_BOTH) {
		ltfsmsg(AIX0005I);
		for (p = 0; p < 2; p++) {
			r = ltfs_capture_index_raw(p, 5, opt->blocksize, opt->out_dir, vol);
			if (!ret)
				ret = r;
		}
	} else {
		ltfsmsg(AIX0006I, (unsigned int)opt->partition, (unsigned long long)opt->start_pos);
		ret = ltfs_capture_index_raw(opt->partition, opt->start_pos, opt->blocksize, opt->out_dir, vol);
	}

	return ret;
}

static int _indextool_validate_options(char *prg_name, struct indextool_opts *opt)
{
	ltfsmsg(AIX0026D);

	/* Validate filename and devname and decide a operation mode*/
	if (opt->filename) {
		opt->mode = OP_CHECK;
	} else if (opt->devname) {
		opt->mode = OP_CAPTURE;
	} else {
		ltfsmsg(AIX0027E);
		return 1;
	}

	/* Validate partition */
	if (opt->partition != PART_BOTH && opt->partition != 0 && opt->partition != 1) {
		ltfsmsg(AIX0041E);
		return 1;
	}

	/* Validate start position */
	if (opt->start_pos < START_POS) {
		ltfsmsg(AIX0049E, (unsigned long long)opt->start_pos);
		return 1;
	}

	ltfsmsg(AIX0028D);
	return 0;
}

static int check_index(struct ltfs_volume *vol, struct indextool_opts *opt, void *args)
{
	int ret = 0;

	ltfsmsg(AIX0044I, opt->filename);

	vol->label->blocksize = opt->blocksize;
	ret = xml_schema_from_file(opt->filename, vol->index, vol);

	if (!ret) {
		ltfsmsg(AIX0045I);
	} else {
		ltfsmsg(AIX0046E, ret);
	}

	return ret;
}

static int capture_index(struct ltfs_volume *vol, struct indextool_opts *opt, void *args)
{
	int ret = INDEXTOOL_OPERATIONAL_ERROR;
	struct libltfs_plugin backend; /* tape driver backend */
	struct libltfs_plugin kmi; /* key manager interface backend */

	/* load the backend, open the tape device, and load a tape */
	ltfsmsg(AIX0007D);
	ret = plugin_load(&backend, "tape", opt->backend_path, opt->config);
	if (ret < 0) {
		ltfsmsg(AIX0009E, opt->backend_path);
		return INDEXTOOL_OPERATIONAL_ERROR;
	}
	if (opt->kmi_backend_name) {
		ret = plugin_load(&kmi, "kmi", opt->kmi_backend_name, opt->config);
		if (ret < 0) {
			ltfsmsg(AIX0010E, opt->kmi_backend_name);
			return INDEXTOOL_OPERATIONAL_ERROR;
		}
	}
	ret = ltfs_device_open(opt->devname, backend.ops, vol);
	if (ret < 0) {
		ltfsmsg(AIX0011E, opt->devname, ret);
		ret = INDEXTOOL_OPERATIONAL_ERROR;
		goto out_unload_backend;
	}
	ret = ltfs_parse_tape_backend_opts(args, vol);
	if (ret < 0) {
		ltfsmsg(AIX0014E);
		goto out_unload_backend;
	}
	if (opt->kmi_backend_name) {
		ret = kmi_init(&kmi, vol);
		if (ret < 0) {
			ltfsmsg(AIX0012E, opt->devname, ret);
			goto out_unload_backend;
		}

		ret = ltfs_parse_kmi_backend_opts(args, vol);
		if (ret < 0) {
			ltfsmsg(AIX0013E);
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
				ltfsmsg(AIX0015E, a->argv[i], a->argv[i + 1] ? a->argv[i + 1] : "");
				ret = INDEXTOOL_USAGE_SYNTAX_ERROR;
				goto out_unload_backend;
			}
		}
	}

	ltfs_load_tape(vol);
	ret = ltfs_wait_device_ready(vol);
	if (ret < 0) {
		ltfsmsg(AIX0016E);
		ret = INDEXTOOL_OPERATIONAL_ERROR;
		goto out_close;
	}

	vol->append_only_mode = false;
	vol->set_pew = false;
	ret = ltfs_setup_device(vol);
	if (ret < 0) {
		ltfsmsg(AIX0016E);
		ret = INDEXTOOL_OPERATIONAL_ERROR;
		goto out_close;
	}
	ltfsmsg(AIX0008D);

	/* A block is read with one command, so the read size cannot exceed what
	 * the drive and the host transfer path support */
	{
		unsigned int max_blksize = 0;

		if (tape_get_max_blocksize(vol->device, &max_blksize) == 0 && max_blksize < opt->blocksize) {
			if (opt->blocksize_given) {
				ltfsmsg(AIX0070E, opt->blocksize, max_blksize);
				ret = INDEXTOOL_USAGE_SYNTAX_ERROR;
				goto out_close;
			}
			opt->blocksize = max_blksize;
			ltfsmsg(AIX0069I, opt->blocksize, max_blksize);
		}
	}

	/* Capture_index */
	ret = _capture(opt, vol);

	/* close the tape device and unload the backend */
	ltfsmsg(AIX0021D);

out_close:
	ltfs_device_close(vol);
	ltfs_volume_free(&vol);
	ltfs_unset_signal_handlers();
	if (ret == INDEXTOOL_NO_ERRORS)
		ltfsmsg(AIX0023D);
out_unload_backend:
	if (ret == INDEXTOOL_NO_ERRORS) {
		ret = plugin_unload(&backend);
		if (ret < 0)
			ltfsmsg(AIX0022W);
		if (opt->kmi_backend_name) {
			ret = plugin_unload(&kmi);
			if (ret < 0)
				ltfsmsg(AIX0029W);
		}
		ret = INDEXTOOL_NO_ERRORS;
	} else {
		plugin_unload(&backend);
		if (opt->kmi_backend_name)
			plugin_unload(&kmi);
	}

	if (ret == INDEXTOOL_NO_ERRORS)
		ltfsmsg(AIX0025I);
	else
		ltfsmsg(AIX0024I, ret);

	return ret;
}

static void show_usage(char *appname, struct config_file *config)
{
	struct libltfs_plugin backend;
	const char *default_backend;
	char *devname = NULL;
	int saved_log_level = ltfs_log_level, saved_syslog_level = ltfs_syslog_level;

	if (ltfs_log_level > LTFS_WARN)
		ltfs_log_level = LTFS_WARN;
	if (ltfs_syslog_level > LTFS_WARN)
		ltfs_syslog_level = LTFS_WARN;

	default_backend = config_file_get_default_plugin("tape", config);
	if (default_backend && plugin_load(&backend, "tape", default_backend, config) == 0) {
		const char *def = ltfs_default_device_name(backend.ops);
		if (def)
			devname = strdup(def);
		plugin_unload(&backend);
	}

	ltfs_log_level = saved_log_level;
	ltfs_syslog_level = saved_syslog_level;

	if (! devname)
		devname = strdup("<devname>");

	fprintf(stderr, "\n");
	ltfsresult(AIX0050I, appname);  /* Usage: %s <options> */
	fprintf(stderr, "\n");
	ltfsresult(AIX0051I);           /* Available options are: */
	ltfsresult(AIX0052I);                                                /* -d, --device=<name> */
	ltfsresult(AIX0053I);                                                /* -p, --partition=<0|1> */
	ltfsresult(AIX0054I, START_POS);                                     /* -s, --start-pos */
	ltfsresult(AIX0055I, OUTPUT_DIR);                                    /* -output-dir */
	ltfsresult(AIX0056I, LTFS_DEFAULT_BLOCKSIZE);                        /* -b, --blocksize */
	ltfsresult(AIX0057I, LTFS_CONFIG_FILE);                              /* -i, --config=<file> */
	ltfsresult(AIX0058I, default_backend);                               /* -e, --backend */
	ltfsresult(AIX0059I, config_file_get_default_plugin("kmi", config)); /* --kmi-backend */
	ltfsresult(AIX0060I);           /* -q, --quiet */
	ltfsresult(AIX0071I);           /* --verbose=<num> */
	ltfsresult(AIX0062I);           /* -V, --version */
	ltfsresult(AIX0063I);           /* -h, --help */
	fprintf(stderr, "\n");
	plugin_usage(appname, "driver", config);
	fprintf(stderr, "\n");
	plugin_usage(appname, "kmi", config);
	fprintf(stderr, "\n");
	ltfsresult(AIX0064I); /* Usage example: */
	ltfsresult(AIX0065I, appname, devname, 0);
	free(devname);
}

/* Main routine */
int main(int argc, char **argv)
{
	struct ltfs_volume *vol;
	struct indextool_opts opt;
	int ret, log_level, syslog_level, i, cmd_args_len;
	char *endptr;
	char *lang, *cmd_args;
	const char *lang_fallback = NULL;
	const char *config_file = NULL;
	void *message_handle;

	int fuse_argc = argc;
	char **fuse_argv = calloc(fuse_argc, sizeof(char *));
	if (! fuse_argv) {
		return INDEXTOOL_OPERATIONAL_ERROR;
	}
	for (i = 0; i < fuse_argc; ++i) {
		fuse_argv[i] = strdup(argv[i]);
		if (! fuse_argv[i]) {
			return INDEXTOOL_OPERATIONAL_ERROR;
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
			fprintf(stderr, "AIX0068E Cannot set the LANG environment variable\n");
			return INDEXTOOL_OPERATIONAL_ERROR;
		}
	}

	/* Start up libltfs with the default logging level. */
#ifndef mingw_PLATFORM
	openlog("altfsindextool", LOG_PID, LOG_USER);
#endif
	ret = ltfs_init(LTFS_INFO, true, false);
	if (ret < 0) {
		ltfsmsg(ALC0001E, ret);
		return INDEXTOOL_OPERATIONAL_ERROR;
	}

	/*  Setup signal handler to terminate cleanly */
	ret = ltfs_set_signal_handlers();
	if (ret < 0) {
		ltfsmsg(ALC0012E);
		return INDEXTOOL_OPERATIONAL_ERROR;
	}

	/* Register messages with libltfs */
	ret = ltfsprintf_load_plugin("bin_altfsindextool", bin_altfsindextool_dat, &message_handle);
	if (ret < 0) {
		ltfsmsg(ALC0011E, ret);
		return INDEXTOOL_OPERATIONAL_ERROR;
	}

	/* Report the locale fallback, now that the messages are available */
	if (lang_fallback)
		ltfsmsg(AIX0067W, lang_fallback);

	/* Set up empty options and load the configuration file. */
	memset(&opt, 0, sizeof(struct indextool_opts));
	opt.verbose = -1;
	opt.blocksize = LTFS_DEFAULT_BLOCKSIZE;
	opt.partition = PART_BOTH;
	opt.start_pos = START_POS;
	opt.out_dir = OUTPUT_DIR;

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
		return INDEXTOOL_OPERATIONAL_ERROR;
	}

	/* Parse all command line arguments */

	optind = 1;
	int num_of_o = 0;
	while (true) {
		int option_index = 0;
		int c = getopt_long(argc, argv, short_options, long_options, &option_index);
		if (c == -1)
			break;

		switch (c) {
			case 'i':
				break;
			case 'e':
				free(opt.backend_path);
				opt.backend_path = strdup(optarg);
				break;
			case 'd':
				opt.devname = strdup(optarg);
				break;
			case 'p':
				opt.partition = atoi(optarg);
				break;
			case 's':
				opt.start_pos = strtoull(optarg, NULL, 0);
				break;
			case '^':
				opt.out_dir = strdup(optarg);
				break;
			case 'b':
				opt.blocksize = atoi(optarg);
				opt.blocksize_given = true;
				break;
			case '-':
				opt.kmi_backend_name = strdup(optarg);
				break;
			case 'q':
				opt.quiet = true;
				break;
			case '$':
				opt.verbose = (int)strtol(optarg, &endptr, 10);
				if (*optarg == '\0' || *endptr != '\0' || opt.verbose < 0) {
					ltfsmsg(AIX0072E, optarg);
					show_usage(argv[0], opt.config);
					return 1;
				}
				break;
			case 'h':
				show_usage(argv[0], opt.config);
				return 0;
			case 'V':
				ltfsresult(AIX0047I, "altfsindextool", PACKAGE_VERSION);
				ltfsresult(AIX0047I, "LTFS Format Specification", LTFS_INDEX_VERSION_STR);
				return 0;
			case '?':
			default:
				show_usage(argv[0], opt.config);
				return INDEXTOOL_USAGE_SYNTAX_ERROR;
		}
	}

	if(argv[optind + num_of_o])
		opt.filename = strdup(argv[optind + num_of_o]);

	if(_indextool_validate_options(argv[0], &opt)) {
		return PROG_USAGE_SYNTAX_ERROR;
	}

	/* Pick up default backend if one wasn't specified before */
	if (! opt.backend_path) {
		const char *default_backend = config_file_get_default_plugin("tape", opt.config);
		if (! default_backend) {
			ltfsmsg(ALC0010E);
			return INDEXTOOL_OPERATIONAL_ERROR;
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
		ltfsmsg(AIX0066E);
		show_usage(argv[0], opt.config);
		return 1;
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

	/* Starting altfsindextool */
	ltfsmsg(AIX0001I, PACKAGE_NAME, PACKAGE_VERSION, log_level);

	/* Show command line arguments */
	for (i = 0, cmd_args_len = 0 ; i < argc; i++) {
		cmd_args_len += strlen(argv[i]) + 1;
	}
	cmd_args = calloc(1, cmd_args_len + 1);
	if (!cmd_args) {
		/* Memory allocation failed */
		ltfsmsg(ALC0002E, "altfsindextool (arguments)");
		return INDEXTOOL_OPERATIONAL_ERROR;
	}
	strcat(cmd_args, argv[0]);
	for (i = 1; i < argc; i++) {
		strcat(cmd_args, " ");
		strcat(cmd_args, argv[i]);
	}
	ltfsmsg(AIX0043I, cmd_args);
	free(cmd_args);

	/* Show build time information */
	ltfsmsg(AIX0003I, BUILD_SYS_FOR);
	ltfsmsg(AIX0004I, BUILD_SYS_GCC);

	/* Show run time information */
	show_runtime_system_info();

	/* Actually altfsindextool logic starts here */
	ret = ltfs_volume_alloc("altfsindextool", &vol);
	if (ret < 0) {
		ltfsmsg(AIX0002E);
		return INDEXTOOL_OPERATIONAL_ERROR;
	}

	switch (opt.mode) {
		case OP_CHECK:
			ret = check_index(vol, &opt, &args);
			break;
		case OP_CAPTURE:
			ret = capture_index(vol, &opt, &args);
			break;
		default:
			ltfsmsg(AIX0042E);
			ret = PROG_USAGE_SYNTAX_ERROR;
			break;
	}

	/* Cleaning up */
	free(opt.backend_path);
	free(opt.kmi_backend_name);
	free(opt.devname);
	config_file_free(opt.config);
	ltfsprintf_unload_plugin(message_handle);
	ltfs_finish();

	return ret;
}
