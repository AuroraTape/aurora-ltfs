/*
**
**  OO_Copyright_BEGIN
**
**
**  Copyright 2010, 2020 IBM Corp. All rights reserved.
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
**  OO_Copyright_END
**
*************************************************************************************
**
** COMPONENT NAME:  IBM Linear Tape File System
**
** FILE NAME:       plugin.c
**
** DESCRIPTION:     Provides functions for working with libltfs plugins.
**
** AUTHORS:         Brian Biskeborn
**                  IBM Almaden Research Center
**                  bbiskebo@us.ibm.com
**
**                  Lucas C. Villa Real
**                  IBM Almaden Research Center
**                  lucasvr@us.ibm.com
**
*************************************************************************************
*/

#ifdef mingw_PLATFORM
#include "arch/win/win_util.h"
#endif
#include <stdlib.h>
#include <string.h>
#ifndef mingw_PLATFORM
#include <dlfcn.h>
#endif
#include <errno.h>

#include "libltfs/ltfs_error.h"
#include "libltfs/ltfslogging.h"
#include "config_file.h"
#include "plugin.h"
#include "tape.h"
#include "kmi.h"
#include "iosched_ops.h"
#include "dcache_ops.h"

/** Static description of one plugin type known to plugin_load(). */
struct plugin_type_info {
	const char *symbol_abi;      /**< Exported ABI descriptor accessor */
	const char *symbol_ops;      /**< Exported operation table accessor */
	const char *symbol_messages; /**< Exported message bundle accessor */
	uint32_t type;               /**< enum ltfs_plugin_type_id */
	uint32_t table_size;         /**< sizeof(struct X_ops) expected by the host, 0 when the
	                                  table belongs to a layer above libaltfs */
};

/**
 * Describe a plugin type.
 * @param type Plugin type name from altfs.conf.
 * @param[out] info Filled on success.
 * @return true when the type is supported, false otherwise.
 *
 * libaltfs knows a changer plugin by its symbol names only. The operation table
 * is defined by libaltfschanger, which gives its size to plugin_load_table().
 */
static bool get_plugin_type_info(const char *type, struct plugin_type_info *info)
{
	if (! strcmp(type, "iosched")) {
		info->symbol_abi = "iosched_get_plugin_abi";
		info->symbol_ops = "iosched_get_ops";
		info->symbol_messages = "iosched_get_message_bundle_name";
		info->type = LTFS_PLUGIN_TYPE_IOSCHED;
		info->table_size = (uint32_t)sizeof(struct iosched_ops);
	} else if (! strcmp(type, "tape")) {
		info->symbol_abi = "tape_dev_get_plugin_abi";
		info->symbol_ops = "tape_dev_get_ops";
		info->symbol_messages = "tape_dev_get_message_bundle_name";
		info->type = LTFS_PLUGIN_TYPE_TAPE;
		info->table_size = (uint32_t)sizeof(struct tape_ops);
	} else if (! strcmp(type, "changer")) {
		info->symbol_abi = "changer_get_plugin_abi";
		info->symbol_ops = "changer_get_ops";
		info->symbol_messages = "changer_get_message_bundle_name";
		info->type = LTFS_PLUGIN_TYPE_CHANGER;
		info->table_size = 0;
	} else if (! strcmp(type, "dcache")) {
		info->symbol_abi = "dcache_get_plugin_abi";
		info->symbol_ops = "dcache_get_ops";
		info->symbol_messages = "dcache_get_message_bundle_name";
		info->type = LTFS_PLUGIN_TYPE_DCACHE;
		info->table_size = (uint32_t)sizeof(struct dcache_ops);
	} else if (! strcmp(type, "kmi")) {
		info->symbol_abi = "kmi_get_plugin_abi";
		info->symbol_ops = "kmi_get_ops";
		info->symbol_messages = "kmi_get_message_bundle_name";
		info->type = LTFS_PLUGIN_TYPE_KMI;
		info->table_size = (uint32_t)sizeof(struct kmi_ops);
	} else {
		return false;
	}

	return true;
}

/**
 * Check that a plugin ABI descriptor is compatible with the host before the
 * operation table is accessed.
 * @param type Plugin type name, for diagnostics.
 * @param name Plugin name, for diagnostics.
 * @param info Expected type and table size.
 * @param abi Descriptor returned by the plugin.
 * @return 0 when compatible, -LTFS_PLUGIN_LOAD otherwise.
 */
static int check_plugin_abi(const char *type, const char *name,
	const struct plugin_type_info *info, const struct ltfs_plugin_abi *abi)
{
	if (! abi || abi->magic != LTFS_PLUGIN_ABI_MAGIC) {
		ltfsmsg(ALP0133E, type, name);
		return -LTFS_PLUGIN_LOAD;
	}

	/* Report an unsupported version before newer fields may have changed. */
	if (abi->abi_version != LTFS_PLUGIN_ABI_VERSION) {
		ltfsmsg(ALP0135E, type, name, (unsigned int)abi->abi_version,
			(unsigned int)LTFS_PLUGIN_ABI_VERSION);
		return -LTFS_PLUGIN_LOAD;
	}

	if (abi->reserved != 0) {
		ltfsmsg(ALP0133E, type, name);
		return -LTFS_PLUGIN_LOAD;
	}

	if (abi->type != info->type) {
		ltfsmsg(ALP0134E, type, name, (unsigned int)abi->type,
			(unsigned int)info->type);
		return -LTFS_PLUGIN_LOAD;
	}

	if (abi->table_size != info->table_size) {
		ltfsmsg(ALP0136E, type, name, (unsigned int)abi->table_size,
			(unsigned int)info->table_size);
		return -LTFS_PLUGIN_LOAD;
	}

	return 0;
}

/**
 * Load a plugin and validate its ABI descriptor against type_info.
 * @param pl Plugin structure to populate.
 * @param type Plugin type name from altfs.conf.
 * @param name The name of the plugin to load.
 * @param config Configuration structure to search for the plugin path.
 * @param type_info Symbols, type and table size the host expects.
 * @return 0 on success or a negative value on error.
 */
static int load_plugin(struct libltfs_plugin *pl, const char *type, const char *name,
	struct config_file *config, const struct plugin_type_info *info)
{
	int ret;
	const char *lib_path, *message_bundle_name;
	void *message_bundle_data;
	struct plugin_type_info type_info = *info;
	const struct ltfs_plugin_abi *abi;
	const struct ltfs_plugin_abi *(*get_abi)(void) = NULL;
	void *(*get_ops)(void) = NULL;
	const char *(*get_messages)(void **) = NULL;

	lib_path = config_file_get_lib(type, name, config);
	if (! lib_path) {
		ltfsmsg(ALP0004E, name);
		return -LTFS_NO_PLUGIN;
	}

	pl->lib_handle = dlopen(lib_path, RTLD_NOW);
	if (! pl->lib_handle) {
		ltfsmsg(ALP0005E, dlerror());
		return -LTFS_PLUGIN_LOAD;
	}

	/* Show loading plugins */
	ltfsmsg(ALP0072I, name, type);

	/*
	 * Obtain and validate the ABI descriptor before resolving or calling the
	 * operation table accessor or reading any entry of the table.
	 */
	get_abi = dlsym(pl->lib_handle, type_info.symbol_abi);
	if (! get_abi) {
		ltfsmsg(ALP0132E, type, name);
		dlclose(pl->lib_handle);
		pl->lib_handle = NULL;
		return -LTFS_PLUGIN_LOAD;
	}

	abi = get_abi();
	ret = check_plugin_abi(type, name, &type_info, abi);
	if (ret < 0) {
		dlclose(pl->lib_handle);
		pl->lib_handle = NULL;
		return ret;
	}

	/* Make sure the plugin knows how to describe its supported operations */
	get_ops = dlsym(pl->lib_handle, type_info.symbol_ops);
	if (! get_ops) {
		ltfsmsg(ALP0007E, dlerror());
		dlclose(pl->lib_handle);
		pl->lib_handle = NULL;
		return -LTFS_PLUGIN_LOAD;
	}

	/* Make sure the plugin knows how to describe its message bundle (if any) */
	get_messages = dlsym(pl->lib_handle, type_info.symbol_messages);
	if (! get_messages) {
		ltfsmsg(ALP0009E, dlerror());
		dlclose(pl->lib_handle);
		pl->lib_handle = NULL;
		return -LTFS_PLUGIN_LOAD;
	}

	/* Ask the plugin what operations and messages it provides */
	pl->ops = get_ops();
	if (! pl->ops) {
		ltfsmsg(ALP0008E);
		dlclose(pl->lib_handle);
		pl->lib_handle = NULL;
		return -LTFS_PLUGIN_LOAD;
	}

	message_bundle_name = get_messages(&message_bundle_data);
	if (message_bundle_name) {
		ret = ltfsprintf_load_plugin(message_bundle_name, message_bundle_data, &pl->messages);
		if (ret < 0) {
			ltfsmsg(ALP0010E, type, name, ret);
			dlclose(pl->lib_handle);
			pl->lib_handle = NULL;
			pl->ops = NULL;
			return ret;
		}
	}

	return 0;
}

int plugin_load(struct libltfs_plugin *pl, const char *type, const char *name,
	struct config_file *config)
{
	struct plugin_type_info type_info;

	CHECK_ARG_NULL(pl, -LTFS_NULL_ARG);
	CHECK_ARG_NULL(type, -LTFS_NULL_ARG);
	CHECK_ARG_NULL(name, -LTFS_NULL_ARG);
	CHECK_ARG_NULL(config, -LTFS_NULL_ARG);

	memset(pl, 0, sizeof(*pl));

	/* A type without a table size here is loaded with plugin_load_table() */
	if (! get_plugin_type_info(type, &type_info) || type_info.table_size == 0) {
		ltfsmsg(ALP0137E, type, name);
		return -LTFS_PLUGIN_LOAD;
	}

	return load_plugin(pl, type, name, config, &type_info);
}

int plugin_load_table(struct libltfs_plugin *pl, const char *type, const char *name,
	struct config_file *config, size_t table_size)
{
	struct plugin_type_info type_info;

	CHECK_ARG_NULL(pl, -LTFS_NULL_ARG);
	CHECK_ARG_NULL(type, -LTFS_NULL_ARG);
	CHECK_ARG_NULL(name, -LTFS_NULL_ARG);
	CHECK_ARG_NULL(config, -LTFS_NULL_ARG);

	memset(pl, 0, sizeof(*pl));

	/* Only for a type whose table libaltfs does not define, and with a size to compare */
	if (! get_plugin_type_info(type, &type_info) || type_info.table_size != 0
		|| table_size == 0 || table_size > UINT32_MAX) {
		ltfsmsg(ALP0137E, type, name);
		return -LTFS_PLUGIN_LOAD;
	}
	type_info.table_size = (uint32_t)table_size;

	return load_plugin(pl, type, name, config, &type_info);
}

int plugin_unload(struct libltfs_plugin *pl)
{
	if (! pl || ! pl->lib_handle)
		return 0;
	ltfsprintf_unload_plugin(pl->messages);

#ifndef VALGRIND_FRIENDLY
	/* Valgrind cannot resolve function name after closing shared library */
	if (dlclose(pl->lib_handle)) {
		ltfsmsg(ALP0006E, dlerror());
		return -LTFS_PLUGIN_UNLOAD;
	}
#endif

	pl->lib_handle = NULL;
	pl->ops = NULL;
	return 0;
}

/**
 * Print the backend's LTFS help message.
 * @param progname the program name
 * @param ops tape operations for the backend
 * @param type Plugin type, must be "iosched", "kmi" or "driver"
 */
static void print_help_message(const char *progname, void *ops, const char * const type)
{
	if (! ops) {
		ltfsmsg(ALC0007W, "ops", __FUNCTION__);
		return;
	}

	if (! strcmp(type, "kmi")) {
		int ret = kmi_print_help_message(ops);
		if (ret < 0) {
			ltfsmsg(ALP0011E);
		}
	} else if (! strcmp(type, "tape"))
		tape_print_help_message(progname, ops);
	else
		ltfsmsg(ALP0012E, type);
}

void plugin_usage(const char* progname, const char *type, struct config_file *config)
{
	struct libltfs_plugin pl = {0};
	char **backends;
	int ret, i;
	int saved_log_level, saved_syslog_level;

	backends = config_file_get_plugins(type, config);
	if (! backends) {
		if (! strcmp(type, "tape"))
			ltfsresult(AFS0100I); /* -o devname=<dev> */
		return;
	}

	/* Suppress plugin-load info chatter while printing help. */
	saved_log_level = ltfs_log_level;
	saved_syslog_level = ltfs_syslog_level;
	if (ltfs_log_level > LTFS_WARN)
		ltfs_log_level = LTFS_WARN;
	if (ltfs_syslog_level > LTFS_WARN)
		ltfs_syslog_level = LTFS_WARN;

	for (i = 0; backends[i] != NULL; ++i) {
		ret = plugin_load(&pl, type, backends[i], config);
		if (ret < 0)
			continue;
		print_help_message(progname, pl.ops, type);
		plugin_unload(&pl);
	}

	ltfs_log_level = saved_log_level;
	ltfs_syslog_level = saved_syslog_level;

	for (i = 0; backends[i] != NULL; ++i)
		free(backends[i]);
	free(backends);
}
