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
** COMPONENT NAME:  Aurora LTFS
**
** FILE NAME:       libltfs/plugin_abi.h
**
** DESCRIPTION:     ABI descriptor of the plugin operation tables. Every plugin
**                  exports <prefix>_get_plugin_abi(), and libaltfs validates
**                  the descriptor before it calls <prefix>_get_ops() or reads
**                  an entry of the table. See docs/developer/design/BACKENDS.md.
**
*************************************************************************************
*/

#ifndef __plugin_abi_h
#define __plugin_abi_h

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * ABI version implemented by this tree.
 *
 * Version 1 was the unversioned interface with only <prefix>_get_ops() and
 * <prefix>_get_message_bundle_name(). Version 2 adds <prefix>_get_plugin_abi()
 * and requires plugins to match the host's type, version and table size.
 */
#define LTFS_PLUGIN_ABI_VERSION 2u

/** Magic value identifying struct ltfs_plugin_abi ("LTFSPLUG") */
#define LTFS_PLUGIN_ABI_MAGIC UINT64_C(0x4C544653504C5547)

/**
 * Plugin types covered by the ABI descriptor.
 *
 * These are the types that have an operation table in this tree. The name
 * "crepos" accepted by the configuration parser has no operation table and is
 * not covered; plugin_load() rejects it as an unsupported plugin type.
 */
enum ltfs_plugin_type_id {
	LTFS_PLUGIN_TYPE_IOSCHED = 1,
	LTFS_PLUGIN_TYPE_TAPE,
	LTFS_PLUGIN_TYPE_CHANGER,
	LTFS_PLUGIN_TYPE_DCACHE,
	LTFS_PLUGIN_TYPE_KMI,
};

/**
 * Plugin ABI descriptor, returned by <prefix>_get_plugin_abi().
 *
 * The descriptor describes the operation table returned by <prefix>_get_ops().
 * The host validates it before it accesses the table. The layout of the fields
 * up to table_size is fixed for an abi_version; any change to them requires a
 * new LTFS_PLUGIN_ABI_VERSION.
 */
struct ltfs_plugin_abi {
	uint64_t magic;        /**< LTFS_PLUGIN_ABI_MAGIC */
	uint32_t abi_version;  /**< LTFS_PLUGIN_ABI_VERSION the plugin was built against */
	uint32_t type;         /**< one of enum ltfs_plugin_type_id */
	uint32_t table_size;   /**< sizeof(struct X_ops) the plugin was built against */
	uint32_t reserved;     /**< must be zero in ABI version 2 */
};

/**
 * Define the exported ABI descriptor accessor of a plugin.
 *
 * @param get_abi Name of the exported accessor function, e.g. iosched_get_plugin_abi.
 * @param plugin_type One of enum ltfs_plugin_type_id.
 * @param ops_type Operation table structure type, for sizeof().
 */
#define LTFS_DEFINE_PLUGIN_ABI(get_abi, plugin_type, ops_type) \
	const struct ltfs_plugin_abi *get_abi(void) \
	{ \
		static const struct ltfs_plugin_abi abi = { \
			.magic = LTFS_PLUGIN_ABI_MAGIC, \
			.abi_version = LTFS_PLUGIN_ABI_VERSION, \
			.type = (plugin_type), \
			.table_size = (uint32_t)sizeof(ops_type), \
			.reserved = 0, \
		}; \
		return &abi; \
	}

#ifdef __cplusplus
}
#endif

#endif /* __plugin_abi_h */
