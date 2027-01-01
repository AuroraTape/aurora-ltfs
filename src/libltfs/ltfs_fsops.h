/*
**
**  AA_Copyright_BEGIN
**
**
**  Copyright 2027,      Aurora Tape Project contributors. All rights reserved.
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
** FILE NAME:       ltfs_fsops.h
**
** DESCRIPTION:     The file system operations a front end calls, as a table of functions.
**                  A front end (the FUSE bridge is one) picks a table when it starts and
**                  calls its files and directories through it. The files of a volume are
**                  one table (volume_fsops.h); other code can offer another.
**
*************************************************************************************
*/

#ifndef __ltfs_fsops_h__
#define __ltfs_fsops_h__

#ifdef __cplusplus
extern "C" {
#endif

#include "ltfs.h"

typedef	struct _ltfs_file_id
{
	uint64_t uid;
	uint64_t ino;
} ltfs_file_id;

/**
 * File system operations behind a front end.
 *
 * The functions take what the functions of volume_fsops.h take, and return what they return.
 * Two arguments are opaque here, because each table has its own:
 *   ctx     what the table works on. A front end passes the pointer it was given with the table.
 *   handle  an open file or directory, as open or create returned it.
 *
 * A table may leave NULL the operations it does not have, from utimens_path down. A front end
 * answers such an operation as not implemented. The functions above utimens_path are required.
 */
struct ltfs_fsops {
	int     (*open)(const char *path, bool open_write, bool use_iosched, void **handle, void *ctx);
	int     (*create)(const char *path, bool isdir, bool readonly, bool overwrite, void **handle,
					  void *ctx);
	int     (*close)(void *handle, bool dirty, bool open_write, bool use_iosched, void *ctx);
	int     (*flush)(void *handle, bool closeflag, void *ctx);
	int     (*getattr)(void *handle, struct dentry_attr *attr, void *ctx);
	int     (*getattr_path)(const char *path, struct dentry_attr *attr, ltfs_file_id *id, void *ctx);
	int     (*readdir)(void *handle, void *buf, ltfs_dir_filler filler, void *filler_priv, void *ctx);
	ssize_t (*read)(void *handle, char *buf, size_t count, off_t offset, void *ctx);
	int     (*write)(void *handle, const char *buf, size_t count, off_t offset, bool isupdatetime,
					 void *ctx);
	int     (*truncate)(void *handle, off_t length, void *ctx);
	int     (*truncate_path)(const char *path, off_t length, ltfs_file_id *id, void *ctx);
	int     (*rename)(const char *from, const char *to, ltfs_file_id *id, void *ctx);
	int     (*unlink)(const char *path, ltfs_file_id *id, void *ctx);
	int     (*utimens_path)(const char *path, const struct ltfs_timespec ts[2], ltfs_file_id *id,
							void *ctx);
	int     (*set_readonly_path)(const char *path, bool readonly, ltfs_file_id *id, void *ctx);
	int     (*setxattr)(const char *path, const char *name, const char *value, size_t size, int flags,
						ltfs_file_id *id, void *ctx);
	int     (*getxattr)(const char *path, const char *name, char *value, size_t size, ltfs_file_id *id,
						void *ctx);
	int     (*listxattr)(const char *path, char *list, size_t size, ltfs_file_id *id, void *ctx);
	int     (*removexattr)(const char *path, const char *name, ltfs_file_id *id, void *ctx);
	int     (*symlink_path)(const char *to, const char *from, ltfs_file_id *id, void *ctx);
	int     (*readlink_path)(const char *path, char *buf, size_t size, ltfs_file_id *id, void *ctx);
};

#ifdef __cplusplus
}
#endif

#endif /* __ltfs_fsops_h__ */
