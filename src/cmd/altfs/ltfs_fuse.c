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
** FILE NAME:       ltfs_fuse.c
**
** DESCRIPTION:     Implements the interface of LTFS with FUSE.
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

#include <limits.h> /* for ULONG_MAX */

#include "ltfs_fuse.h"
#include "libltfs/volume_fsops.h"
#include "libltfs/iosched.h"
#include "libltfs/pathname.h"
#include "libltfs/xattr.h"
#include "libltfs/periodic_sync.h"
#include "libltfs/arch/time_internal.h"
#include "libltfs/arch/errormap.h"
#include "libltfs/kmi.h"

#ifdef mingw_PLATFORM
#include "libltfs/arch/win/win_util.h"
#endif

#if (__WORDSIZE == 64 || ULONG_MAX == 0xffffffffffffffffUL)
#define FILEHANDLE_TO_STRUCT(fh) ((struct ltfs_file_handle *)(uint64_t)(fh))
#define STRUCT_TO_FILEHANDLE(de) ((uint64_t)(de))
#else
#define FILEHANDLE_TO_STRUCT(fh) ((struct ltfs_file_handle *)(uint32_t)(fh))
#define STRUCT_TO_FILEHANDLE(de) ((uint64_t)(uint32_t)(de))
#endif

#ifdef mingw_PLATFORM
static struct fuse_context *context;
#define fuse_get_context() context
#endif

#define FUSE_REQ_ENTER(r)   REQ_NUMBER(REQ_STAT_ENTER, REQ_FUSE, r)
#define FUSE_REQ_EXIT(r)    REQ_NUMBER(REQ_STAT_EXIT,  REQ_FUSE, r)

struct ltfs_file_handle *_new_ltfs_file_handle(struct file_info *fi)
{
	int ret;
	struct ltfs_file_handle *file = calloc(1, sizeof(struct ltfs_file_handle));
	if (! file) {
		ltfsmsg(ALC0002E, "file structure");
		return NULL;
	}
	ret = ltfs_mutex_init(&file->lock);
	if (ret) {
		ltfsmsg(ALC0003E, ret);
		free(file);
		return NULL;
	}
	file->file_info = fi;
	file->dirty = false;
	return file;
}

void _free_ltfs_file_handle(struct ltfs_file_handle *file)
{
	if (file) {
		ltfs_mutex_destroy(&file->lock);
		free(file);
	}
}

static struct file_info *_new_file_info(const char *path)
{
	int ret;
	struct file_info *fi = calloc(1, sizeof(struct file_info));
	if (! fi) {
		ltfsmsg(ALC0002E, __FUNCTION__);
		return NULL;
	}
	ret = ltfs_mutex_init(&fi->lock);
	if (ret) {
		ltfsmsg(ALC0003E, ret);
		free(fi);
		return NULL;
	}
	if (path) {
		fi->path = strdup(path);
		if (! fi->path) {
			ltfsmsg(ALC0002E, "_new_file_info: path");
			ltfs_mutex_destroy(&fi->lock);
			free(fi);
			return NULL;
		}
	}
	fi->open_count = 1;
	return fi;
}

static void _free_file_info(struct file_info *fi)
{
	if (fi) {
		if (fi->path)
			free(fi->path);
		ltfs_mutex_destroy(&fi->lock);
		free(fi);
	}
}

/**
 * Retrieve file handle information for a dentry.
 * If no handle information exists, it is allocated and saved.
 * The open_file structure returned from this function should be released later using
 * _file_close().
 * @param path Path used to open this file. May be NULL.
 * @param d File handle to get information for. If NULL, a dummy handle information structure
 *          is returned.
 * @param spare A preallocated open_file structure. If present, it will be used instead of
 *              allocating memory. May be NULL.
 * @param priv LTFS private data.
 * @return File handle information, or NULL if memory allocation failed or if 'priv' is NULL.
 */
static struct file_info *_file_open(const char *path, void *d, struct file_info *spare,
									struct ltfs_fuse_data *priv)
{
	struct file_info *fi = NULL;
	CHECK_ARG_NULL(priv, NULL);
	ltfs_mutex_lock(&priv->file_table_lock);
	if (priv->file_table)
		HASH_FIND_PTR(priv->file_table, &d, fi);
	if (! fi) {
		fi = spare ? spare : _new_file_info(path);
		if (! fi) {
			ltfs_mutex_unlock(&priv->file_table_lock);
			return NULL;
		}
		fi->dentry_handle = d;
		HASH_ADD_PTR(priv->file_table, dentry_handle, fi);
	} else {
		ltfs_mutex_lock(&fi->lock);
		fi->open_count++;
		ltfs_mutex_unlock(&fi->lock);
	}
	ltfs_mutex_unlock(&priv->file_table_lock);
	return fi;
}

/**
 * Release a file_info structure obtained using _file_open().
 * The file_info structure is freed if there are no references left.
 */
static void _file_close(struct file_info *fi, struct ltfs_fuse_data *priv)
{
	bool do_free = false;
	if (fi && priv) {
		ltfs_mutex_lock(&priv->file_table_lock);
		ltfs_mutex_lock(&fi->lock);
		fi->open_count--;
		if (fi->open_count == 0) {
			HASH_DEL(priv->file_table, fi);
			do_free = true;
		}
		ltfs_mutex_unlock(&fi->lock);
		ltfs_mutex_unlock(&priv->file_table_lock);
		if (do_free)
			_free_file_info(fi);
	}
}

const char *_dentry_name(const char *path, struct file_info *fi)
{
	if (path)
		return path;
	else if (fi->path)
		return fi->path;
	else
		return "(unnamed)";
}

/*
 * What the table of the operations works on: the volume, or nothing for the tree of a tape
 * library, which is one for the process.
 */
#define FSOPS_CTX(priv) ((priv)->tapelib ? (void *) (priv)->tapelib : (void *) (priv)->data)

/* The uid of an open file, for the trace. A handle of the tree of a tape library has none. */
static inline uint64_t _handle_uid(void *handle, struct ltfs_fuse_data *priv)
{
	return priv->tapelib ? 0 : ((struct dentry *) handle)->uid;
}

static void _ltfs_fuse_attr_to_stat(struct stat *stbuf, struct dentry_attr *attr,
	struct ltfs_fuse_data *priv)
{
	stbuf->st_dev = LTFS_SUPER_MAGIC;
	stbuf->st_ino = attr->uid;
	if (attr->isslink) {
		stbuf->st_mode = S_IFLNK | 0777;
	} else {
		stbuf->st_mode = ((attr->isdir ? S_IFDIR : S_IFREG) | (attr->readonly ? 0555 : 0777)) &
			(attr->isdir ? priv->dir_mode : priv->file_mode);
	}
	/* The table of the operations set the permission bits itself */
	if (attr->perm && ! attr->isslink)
		stbuf->st_mode = (attr->isdir ? S_IFDIR : S_IFREG) | attr->perm;
	stbuf->st_nlink = attr->nlink;
	stbuf->st_rdev = 0; /* no special files on LTFS volumes */
	if (priv->tapelib) {
		/* The tree of a tape library is of the user who mounted it */
		stbuf->st_uid = getuid();
		stbuf->st_gid = getgid();
	} else if (priv->perm_override) {
		stbuf->st_uid = priv->mount_uid;
		stbuf->st_gid = priv->mount_gid;
	} else {
		stbuf->st_uid = fuse_get_context()->uid;
		stbuf->st_gid = fuse_get_context()->gid;
	}
	stbuf->st_size = attr->size;
	stbuf->st_blksize = attr->blocksize;
	stbuf->st_blocks = (attr->alloc_size + 511) / 512; /* this field is in 512-byte units */

#ifdef __APPLE__
	stbuf->st_atimespec = timespec_from_ltfs_timespec(&attr->access_time);
	stbuf->st_mtimespec = timespec_from_ltfs_timespec(&attr->modify_time);
	stbuf->st_ctimespec = timespec_from_ltfs_timespec(&attr->change_time);
	#ifdef _DARWIN_USE_64_BIT_INODE
	stbuf->st_birthtimespec = timespec_from_ltfs_timespec(&attr->create_time);
	#endif
#else
	stbuf->st_atim = timespec_from_ltfs_timespec(&attr->access_time);
	stbuf->st_mtim = timespec_from_ltfs_timespec(&attr->modify_time);
	stbuf->st_ctim = timespec_from_ltfs_timespec(&attr->change_time);
#endif
}

int ltfs_fuse_fgetattr(const char *path, struct stat *stbuf, struct fuse_file_info *fi)
{
	struct ltfs_fuse_data *priv = fuse_get_context()->private_data;
	struct ltfs_file_handle *file = FILEHANDLE_TO_STRUCT(fi->fh);
	struct dentry_attr attr;
	int ret;

	ltfs_request_trace(FUSE_REQ_ENTER(REQ_FGETATTR), (uint64_t)fi, 0);

	ltfsmsg(AFS0026D, _dentry_name(path, file->file_info));

	ret = priv->fsops->getattr(file->file_info->dentry_handle, &attr, FSOPS_CTX(priv));

	if (ret == 0)
		_ltfs_fuse_attr_to_stat(stbuf, &attr, priv);

	ltfs_request_trace(FUSE_REQ_EXIT(REQ_FGETATTR), ret,
					   _handle_uid(file->file_info->dentry_handle, priv));

	return errormap_fuse_error(ret);
}

int ltfs_fuse_getattr(const char *path, struct stat *stbuf)
{
	struct ltfs_fuse_data *priv = fuse_get_context()->private_data;
	struct dentry_attr attr;
	ltfs_file_id id;
	int ret;

	ltfs_request_trace(FUSE_REQ_ENTER(REQ_GETATTR), 0, 0);

	ltfsmsg(AFS0027D, path);

	ret = priv->fsops->getattr_path(path, &attr, &id, FSOPS_CTX(priv));

	if (ret == 0)
		_ltfs_fuse_attr_to_stat(stbuf, &attr, priv);

	ltfs_request_trace(FUSE_REQ_EXIT(REQ_GETATTR), ret, id.uid);

	return errormap_fuse_error(ret);
}


#ifdef __APPLE__
/**
 * Refuse a write to a file whose LTFS read-only flag is set, when the FUSE
 * layer does not do it for us.
 *
 * altfs mounts with default_permissions and leaves the mode checks to the
 * kernel. macFUSE's FSKit backend implements neither default_permissions
 * nor the caller's identity, so a file made read-only by chmod would still
 * open for writing there. On macOS the read-only flag (the only permission
 * LTFS stores, see ltfs_fuse_chmod()) is therefore checked here, on the
 * operations the kernel would refuse on a file without write permission:
 * open for writing, truncate, setxattr and removexattr. The backend is not
 * told apart: with the macFUSE kernel extension the kernel has already
 * refused for ordinary users, and the check costs one getattr per write
 * open, truncate or xattr write there. FSKit does not deliver the caller's
 * identity either, so the check applies to root as well, on both
 * backends, where Linux lets root through. The volume-level read-only
 * state is enforced by libltfs on every path.
 * @param path path of the file, for the message
 * @param attr attributes of the file
 * @return 0 when the write may proceed, -LTFS_RDONLY_FILE when the file is
 *         read-only
 */
static int _ltfs_fuse_check_writable(const char *path, const struct dentry_attr *attr)
{
	if (attr->isdir || ! attr->readonly)
		return 0;

	ltfsmsg(AFS0161D, path);
	return -LTFS_RDONLY_FILE;
}

/**
 * _ltfs_fuse_check_writable() for a path.
 * @param path path of the file
 * @param priv LTFS fuse data
 * @return 0 when the write may proceed, or a negative LTFS error:
 *         -LTFS_RDONLY_FILE when the file is read-only, the lookup's error
 *         otherwise. The caller maps it with errormap_fuse_error().
 */
static int _ltfs_fuse_check_writable_path(const char *path, struct ltfs_fuse_data *priv)
{
	struct dentry_attr attr;
	ltfs_file_id id;
	int ret;

	ret = priv->fsops->getattr_path(path, &attr, &id, FSOPS_CTX(priv));
	if (ret < 0)
		return ret;

	return _ltfs_fuse_check_writable(path, &attr);
}
#endif /* __APPLE__ */

int ltfs_fuse_access(const char *path, int mode)
{
	ltfs_request_trace(FUSE_REQ_ENTER(REQ_ACCESS), 0, 0);
	ltfs_request_trace(FUSE_REQ_EXIT(REQ_ACCESS), 0, 0);
	return 0;
}

int ltfs_fuse_statfs(const char *path, struct statvfs *buf)
{
#ifndef mingw_PLATFORM
	int ret;
	struct ltfs_fuse_data *priv = fuse_get_context()->private_data;
	struct statvfs *stats = &priv->fs_stats;
	struct device_capacity blockstat;

	ltfs_request_trace(FUSE_REQ_ENTER(REQ_STATFS), 0, 0);

#ifdef __linux__
	if (priv->tapelib) {
		/* The root of a tape library holds no data, and its volumes answer for themselves:
		 * the sums over its cartridges. No file spans cartridges, so they are not the
		 * size of what can be written in one piece. */
		uint64_t blocks = 0, left = 0, writable = 0;

		tapelib_capacity(priv->tapelib, &blocks, &left, &writable);
		memset(buf, 0, sizeof(*buf));
		buf->f_bsize = buf->f_frsize = TAPELIB_BLOCK_SIZE;
		buf->f_blocks = blocks;
		buf->f_bfree = left;
		buf->f_bavail = writable;
		buf->f_namemax = 255;
		ltfs_request_trace(FUSE_REQ_EXIT(REQ_STATFS), 0, 0);
		return 0;
	}
#endif

	memset(&blockstat, 0, sizeof(blockstat));

	ret = ltfs_capacity_data(&blockstat, priv->data);
	if (ret < 0) {
		ltfs_request_trace(FUSE_REQ_EXIT(REQ_STATFS), ret, 0);
		return errormap_fuse_error(ret);
	}

	stats->f_blocks = blockstat.total_dp;           /* Total tape capacity */
	stats->f_bfree = blockstat.remaining_dp;        /* Remaining tape capacity */
	stats->f_bavail = stats->f_bfree;               /* Blocks available for normal user (ignored) */

#ifdef __APPLE__
	stats->f_files = UINT_MAX;
	stats->f_ffree = UINT_MAX - ltfs_get_file_count(priv->data);
	memcpy(buf, stats, sizeof(struct statvfs));

	/* With MacFUSE, we use an f_frsize not equal to the file system block size.
	 * Need to adjust the block counts so they're in units of the reported f_frsize. */
	double scale = ltfs_get_blocksize(priv->data) / (double)stats->f_frsize;
	buf->f_blocks *= scale;
	buf->f_bfree  *= scale;
	buf->f_bavail *= scale;
#else
	stats->f_files = UINT64_MAX;
	stats->f_ffree = UINT64_MAX - ltfs_get_file_count(priv->data);
	memcpy(buf, stats, sizeof(struct statvfs));
#endif /* __APPLE__ */

	ltfs_request_trace(FUSE_REQ_EXIT(REQ_STATFS), 0, 0);

#endif /* mingw_PLATFORM */

	return 0;
}

int ltfs_fuse_open(const char *path, struct fuse_file_info *fi)
{
	struct ltfs_fuse_data *priv = fuse_get_context()->private_data;
	struct ltfs_file_handle *file;
	struct file_info *file_info;
	void *dentry_handle;
	int ret;
	bool open_write;

	ltfs_request_trace(FUSE_REQ_ENTER(REQ_OPEN), (uint64_t)fi->flags, 0);

	if ((fi->flags & O_WRONLY) == O_WRONLY)
		ltfsmsg(AFS0028D, path, "write-only");
	else if ((fi->flags & O_RDWR) == O_RDWR)
		ltfsmsg(AFS0028D, path, "read-write");
	else /* read-only */
		ltfsmsg(AFS0028D, path, "read-only");
	open_write = (((fi->flags & O_WRONLY) == O_WRONLY) || ((fi->flags & O_RDWR) == O_RDWR));

	/* Open the file */
	ret = priv->fsops->open(path, open_write, true, &dentry_handle, FSOPS_CTX(priv));
	if (ret < 0) {
		ltfs_request_trace(FUSE_REQ_EXIT(REQ_OPEN), ret, 0);
		return errormap_fuse_error(ret);
	}

#ifdef __APPLE__
	/* Refuse to open a read-only file for writing when the FUSE layer
	 * has not already done so */
	if (open_write) {
		struct dentry_attr attr;

		ret = priv->fsops->getattr(dentry_handle, &attr, FSOPS_CTX(priv));
		if (ret == 0)
			ret = _ltfs_fuse_check_writable(path, &attr);
		if (ret < 0) {
			priv->fsops->close(dentry_handle, false, open_write, true, FSOPS_CTX(priv));
			ret = errormap_fuse_error(ret);
			ltfs_request_trace(FUSE_REQ_EXIT(REQ_OPEN), ret, 0);
			return ret;
		}
	}
#endif

	/* Get file information and create a file handle */
	file_info = _file_open(path, dentry_handle, NULL, priv);
	if (file_info)
		file = _new_ltfs_file_handle(file_info);
	if (! file_info || ! file) {
		if (file_info)
			_file_close(file_info, priv);
		priv->fsops->close(dentry_handle, false, open_write, true, FSOPS_CTX(priv));
		ltfs_request_trace(FUSE_REQ_EXIT(REQ_OPEN), -ENOMEM, 0);
		return -ENOMEM;
	}

	fi->fh = STRUCT_TO_FILEHANDLE(file);

#ifdef __APPLE__
    /* Comment from MacFUSE author about direct_io on OSX:
     * direct_io is a rather abnormal mode of operation from Mac OS X's
     * standpoint. Unless your file system requires this mode, I wouldn't
     * recommend using this option.
     */
    fi->direct_io  = 0;
    fi->keep_cache = 0;
#else
#if FUSE_VERSION <= 27
	/* for FUSE <= 2.7, set direct_io when opening for write */
	if (((fi->flags & O_WRONLY) == O_WRONLY) || ((fi->flags & O_RDWR) == O_RDWR))
		fi->direct_io = 1;
	fi->keep_cache = 0;
#else
	/* cannot set keep cache if any process has the file open with direct_io set! so only
	 * set it on newer FUSE versions, where we don't use direct_io. */
	fi->direct_io = 0;
	fi->keep_cache = 1;
#endif
	if (priv->tapelib) {
		/* A text of a tape library is made when its file is opened, and its size is not
		 * known before: it is read as it is, without the page cache */
		fi->direct_io = 1;
		fi->keep_cache = 0;
	} else if (priv->data->mount_type == MOUNT_ROLLBACK_META) {
		/* An index-only mount has no file contents to cache, and reading them fails with
		 * -LTFS_INDEX_ONLY (ENODATA). Bypass the page cache so that this errno reaches the
		 * application: since Linux 7.0 the buffered read path of FUSE (iomap) reports every
		 * failed read as EIO, whatever the daemon answered. */
		fi->direct_io = 1;
		fi->keep_cache = 0;
	}
#endif

	ltfs_request_trace(FUSE_REQ_EXIT(REQ_OPEN), 0,
					   _handle_uid(file->file_info->dentry_handle, priv));

	return 0;
}

static int _ltfs_fuse_do_flush(struct ltfs_file_handle *file, struct ltfs_fuse_data *priv,
	const char *caller)
{
	bool dirty;
	int ret = 0;

	ltfs_mutex_lock(&file->lock);
	dirty = file->dirty;
	ltfs_mutex_unlock(&file->lock);

	if (dirty) {
		ret = priv->fsops->flush(file->file_info->dentry_handle, false, FSOPS_CTX(priv));
		if (ret < 0)
			ltfsmsg(AFS0019E, caller);
		else {
			ltfs_mutex_lock(&file->lock);
			file->dirty = false;
			ltfs_mutex_unlock(&file->lock);
		}
	}

	return errormap_fuse_error(ret);
}

int ltfs_fuse_release(const char *path, struct fuse_file_info *fi)
{
	struct ltfs_fuse_data *priv = fuse_get_context()->private_data;
	struct ltfs_file_handle *file = FILEHANDLE_TO_STRUCT(fi->fh);
	bool dirty, write_index, open_write;
	uint64_t uid;
	int ret;

	ltfs_request_trace(FUSE_REQ_ENTER(REQ_RELEASE), 0, 0);

	ltfsmsg(AFS0031D, _dentry_name(path, file->file_info));

	uid = _handle_uid(file->file_info->dentry_handle, priv);

#ifdef __APPLE__
	/* macFUSE's FSKit backend sends neither FLUSH nor FSYNC, so a file
	 * written through it still has data in the I/O scheduler when it is
	 * released, and volume_fsops_close() would count the file's blocks
	 * before that data is written. Do here what the FLUSH that precedes
	 * every RELEASE on the other backends does; with the macFUSE kernel
	 * extension that FLUSH has already cleared the dirty flag and this
	 * does nothing. When it fails the handle stays dirty and the close
	 * below writes the data out as before (the failure is logged by
	 * _ltfs_fuse_do_flush(), and the block count then misses what the
	 * close wrote), so the result of the close is the result of the
	 * release. */
	_ltfs_fuse_do_flush(file, priv, __FUNCTION__);
#endif

	/* Should this file's buffers be flushed? */
	ltfs_mutex_lock(&file->lock);
	dirty = file->dirty;
	ltfs_mutex_unlock(&file->lock);

	/* Should an index be written? */
	ltfs_mutex_lock(&file->file_info->lock);
	write_index = (priv->sync_type == LTFS_SYNC_CLOSE) ? file->file_info->write_index : false;
	ltfs_mutex_unlock(&file->file_info->lock);

	open_write = (((fi->flags & O_WRONLY) == O_WRONLY) || ((fi->flags & O_RDWR) == O_RDWR));
	ret = priv->fsops->close(file->file_info->dentry_handle, dirty, open_write, true, FSOPS_CTX(priv));
	if (write_index && ! priv->tapelib) {
		ltfs_set_commit_message_reason(SYNC_CLOSE, priv->data);
		ltfs_sync_index(SYNC_CLOSE, true, LTFS_INDEX_AUTO, priv->data);
	}

	_file_close(file->file_info, priv);
	_free_ltfs_file_handle(file);

	ltfs_request_trace(FUSE_REQ_EXIT(REQ_RELEASE), ret, uid);

	return errormap_fuse_error(ret);
}

int ltfs_fuse_opendir(const char *path, struct fuse_file_info *fi)
{
	struct ltfs_fuse_data *priv = fuse_get_context()->private_data;
	struct ltfs_file_handle *file;
	struct file_info *file_info;
	void *dentry_handle;
	int ret;
	bool open_write;

	ltfs_request_trace(FUSE_REQ_ENTER(REQ_OPENDIR), (uint64_t)fi->flags, 0);

	ltfsmsg(AFS0029D, path);

	open_write = (((fi->flags & O_WRONLY) == O_WRONLY) || ((fi->flags & O_RDWR) == O_RDWR));

	/* Open the file */
	ret = priv->fsops->open(path, open_write, false, &dentry_handle,
						  FSOPS_CTX(priv));
	if (ret < 0) {
		ltfs_request_trace(FUSE_REQ_EXIT(REQ_OPENDIR), ret, 0);
		return errormap_fuse_error(ret);
	}

	/* Get file information and create a file handle */
	file_info = _file_open(path, dentry_handle, NULL, priv);
	if (file_info)
		file = _new_ltfs_file_handle(file_info);
	if (! file_info || ! file) {
		if (file_info)
			_file_close(file_info, priv);
		priv->fsops->close(dentry_handle, false, false, false, FSOPS_CTX(priv));
		ltfs_request_trace(FUSE_REQ_EXIT(REQ_OPENDIR), -ENOMEM, 0);
		return -ENOMEM;
	}

	fi->fh = STRUCT_TO_FILEHANDLE(file);

	ltfs_request_trace(FUSE_REQ_EXIT(REQ_OPENDIR), 0,
					   _handle_uid(file->file_info->dentry_handle, priv));

	return 0;
}

int ltfs_fuse_releasedir(const char *path, struct fuse_file_info *fi)
{
	struct ltfs_fuse_data *priv = fuse_get_context()->private_data;
	struct ltfs_file_handle *file = FILEHANDLE_TO_STRUCT(fi->fh);
	uint64_t uid;
	int ret;

	ltfs_request_trace(FUSE_REQ_ENTER(REQ_RELEASEDIR), 0, 0);

	ltfsmsg(AFS0030D, _dentry_name(path, file->file_info));

	uid = _handle_uid(file->file_info->dentry_handle, priv);

	ret = priv->fsops->close(file->file_info->dentry_handle, false, false, false, FSOPS_CTX(priv));

	_file_close(file->file_info, priv);
	_free_ltfs_file_handle(file);
	ltfs_request_trace(FUSE_REQ_EXIT(REQ_RELEASEDIR), ret, uid);

	return errormap_fuse_error(ret);
}

/* TODO: treat this like a regular fsync? */
int ltfs_fuse_fsyncdir(const char *path, int flags, struct fuse_file_info *fi)
{
	ltfs_request_trace(FUSE_REQ_ENTER(REQ_FSYNCDIR), 0, 0);
	ltfs_request_trace(FUSE_REQ_EXIT(REQ_FSYNCDIR), 0, 0);
	return 0;
}

int ltfs_fuse_fsync(const char *path, int isdatasync, struct fuse_file_info *fi)
{
	struct ltfs_fuse_data *priv = fuse_get_context()->private_data;
	struct ltfs_file_handle *file = FILEHANDLE_TO_STRUCT(fi->fh);
	uint64_t uid;
	int ret;

	ltfs_request_trace(FUSE_REQ_ENTER(REQ_FSYNC), (uint64_t)isdatasync, 0);

	ltfsmsg(AFS0032D, _dentry_name(path, file->file_info));
	uid = _handle_uid(file->file_info->dentry_handle, priv);
	ret = _ltfs_fuse_do_flush(file, priv, __FUNCTION__);

	ltfs_request_trace(FUSE_REQ_EXIT(REQ_FSYNC), ret, uid);

	return errormap_fuse_error(ret);
}

int ltfs_fuse_flush(const char *path, struct fuse_file_info *fi)
{
	struct ltfs_fuse_data *priv = fuse_get_context()->private_data;
	struct ltfs_file_handle *file = FILEHANDLE_TO_STRUCT(fi->fh);
	uint64_t uid;
	int ret;

	ltfs_request_trace(FUSE_REQ_ENTER(REQ_FLUSH), 0, 0);

	ltfsmsg(AFS0033D, _dentry_name(path, file->file_info));
	uid = _handle_uid(file->file_info->dentry_handle, priv);
	ret = _ltfs_fuse_do_flush(file, priv, __FUNCTION__);

	ltfs_request_trace(FUSE_REQ_EXIT(REQ_FLUSH), ret, uid);

	return errormap_fuse_error(ret);
}

int ltfs_fuse_utimens(const char *path, const struct timespec ts[2])
{
	struct ltfs_fuse_data *priv = fuse_get_context()->private_data;
	struct ltfs_timespec tsTmp[2];
	ltfs_file_id id;
	int ret;

	/* The table in use has no such operation */
	if (! priv->fsops->utimens_path)
		return -ENOSYS;

	ltfs_request_trace(FUSE_REQ_ENTER(REQ_UTIMENS), 0, 0);

	tsTmp[0] = ltfs_timespec_from_timespec(&ts[0]);
	tsTmp[1] = ltfs_timespec_from_timespec(&ts[1]);

#if defined(UTIME_NOW) && defined(UTIME_OMIT)
	/* flag_utime_omit_ok is set, so the kernel passes the UTIME_NOW /
	 * UTIME_OMIT markers through instead of resolving partial updates
	 * itself. Resolve them here: NOW becomes the current time, OMIT
	 * keeps the time already stored in the dentry. */
	if (ts[0].tv_nsec == UTIME_NOW || ts[1].tv_nsec == UTIME_NOW) {
		struct ltfs_timespec now;

		get_current_timespec(&now);
		if (ts[0].tv_nsec == UTIME_NOW)
			tsTmp[0] = now;
		if (ts[1].tv_nsec == UTIME_NOW)
			tsTmp[1] = now;
	}
	if (ts[0].tv_nsec == UTIME_OMIT || ts[1].tv_nsec == UTIME_OMIT) {
		struct dentry_attr attr;

		/* Not reachable through libfuse (it calls utimens only when at
		 * least one time is being set); kept as a cheap no-op guard. */
		if (ts[0].tv_nsec == UTIME_OMIT && ts[1].tv_nsec == UTIME_OMIT) {
			ltfs_request_trace(FUSE_REQ_EXIT(REQ_UTIMENS), 0, 0);
			return 0;
		}

		ret = priv->fsops->getattr_path(path, &attr, &id, FSOPS_CTX(priv));
		if (ret < 0) {
			ltfs_request_trace(FUSE_REQ_EXIT(REQ_UTIMENS), ret, id.uid);
			ltfsmsg(ALC0014E, "utimens", path, 0, 0);
			return errormap_fuse_error(ret);
		}
		if (ts[0].tv_nsec == UTIME_OMIT)
			tsTmp[0] = attr.access_time;
		if (ts[1].tv_nsec == UTIME_OMIT)
			tsTmp[1] = attr.modify_time;
	}
#endif

	ltfsmsg(AFS0034D, path);
	ret = priv->fsops->utimens_path(path, tsTmp, &id, FSOPS_CTX(priv));

	ltfs_request_trace(FUSE_REQ_EXIT(REQ_UTIMENS), ret, id.uid);

	if (ret)
		ltfsmsg(ALC0014E, "utimens", path, 0, 0);

	return errormap_fuse_error(ret);
}

/**
 * Change the mode of a file or directory. Since LTFS does not support full Unix permissions,
 * this function just sets or clears the read-only flag.
 */
int ltfs_fuse_chmod(const char *path, mode_t mode)
{
	struct ltfs_fuse_data *priv = fuse_get_context()->private_data;
	ltfs_file_id id;
	int ret;
	bool new_readonly = (mode & 0222) ? false : true;

	/* The table in use has no such operation */
	if (! priv->fsops->set_readonly_path)
		return -ENOSYS;

	ltfs_request_trace(FUSE_REQ_ENTER(REQ_CHMOD), (uint64_t)mode, 0);

	ltfsmsg(AFS0035D, path);
	ret = priv->fsops->set_readonly_path(path, new_readonly, &id, FSOPS_CTX(priv));

	ltfs_request_trace(FUSE_REQ_EXIT(REQ_CHMOD), ret, id.uid);

	if (ret)
		ltfsmsg(ALC0014E, "chmod", path, mode, 0);

	return errormap_fuse_error(ret);
}

/**
 * Set ownership of a file or directory. Succeeds, but has no effect: user/group are
 * controlled by mount-time options uid and gid.
 */
int ltfs_fuse_chown(const char *path, uid_t user, gid_t group)
{
	ltfs_request_trace(FUSE_REQ_ENTER(REQ_CHOWN), ((uint64_t)user << 32) + group, 0);
	ltfs_request_trace(FUSE_REQ_EXIT(REQ_CHOWN), 0, 0);
	return 0;
}

int ltfs_fuse_create(const char *path, mode_t mode, struct fuse_file_info *fi)
{
	struct ltfs_fuse_data *priv = fuse_get_context()->private_data;
	struct ltfs_file_handle *file;
	struct file_info *file_info, *new_file_info;
	void *dentry_handle; /* might be a dentry or a dentry_proxy */
	bool readonly;
	bool overwrite;
	int ret;

	ltfs_request_trace(FUSE_REQ_ENTER(REQ_CREATE), (uint64_t)fi->flags, 0);

	ltfsmsg(AFS0036D, path);

	readonly = ! (mode & priv->file_mode & 0222);

	/* Allocate file handle and information */
	file = _new_ltfs_file_handle(NULL);
	if (! file) {
		ltfs_request_trace(FUSE_REQ_EXIT(REQ_CREATE), -ENOMEM, 0);
		return -ENOMEM;
	}
	file_info = _new_file_info(path);
	if (! file_info) {
		_free_ltfs_file_handle(file);
		ltfs_request_trace(FUSE_REQ_EXIT(REQ_CREATE), -ENOMEM, 1);
		return -ENOMEM;
	}

	overwrite = ((!(fi->flags & O_RDONLY) && !(fi->flags & O_APPEND) && !(fi->flags & O_NONBLOCK)) || (fi->flags & O_TRUNC));

	/* Create the file */
	ret = priv->fsops->create(path, false, readonly, overwrite, &dentry_handle, FSOPS_CTX(priv));
	if (ret < 0) {
		_free_file_info(file_info);
		_free_ltfs_file_handle(file);
		ltfs_request_trace(FUSE_REQ_EXIT(REQ_CREATE), ret, 0);
		return errormap_fuse_error(ret);
	}

	/* Save handle */
	new_file_info = _file_open(path, dentry_handle, file_info, priv);
	if (file_info != new_file_info)
		_free_file_info(file_info);
	file->file_info = new_file_info;

	fi->fh = STRUCT_TO_FILEHANDLE(file);

#ifdef __APPLE__
    /* Comment from MacFUSE author about direct_io on OSX:
     * direct_io is a rather abnormal mode of operation from Mac OS X's
     * standpoint. Unless your file system requires this mode, I wouldn't
     * recommend using this option.
     */
    fi->direct_io  = 0;
    fi->keep_cache = 0;
#else
#if FUSE_VERSION <= 27
	/* for FUSE <= 2.7, set direct_io when creating */
	fi->direct_io = 1;
	fi->keep_cache = 0;
#else
	/* cannot set keep cache if any process has the file open with direct_io set! so only
	 * set it on newer FUSE versions, where we don't use direct_io. */
	fi->direct_io = 0;
	fi->keep_cache = 1;
#endif
#endif

	ltfs_request_trace(FUSE_REQ_EXIT(REQ_CREATE), 0,
					   _handle_uid(file->file_info->dentry_handle, priv));

	return 0;
}

int ltfs_fuse_mkdir(const char *path, mode_t mode)
{
	struct ltfs_fuse_data *priv = fuse_get_context()->private_data;
	void *dentry_handle;
	uint64_t uid = 0;
	int ret;

	ltfs_request_trace(FUSE_REQ_ENTER(REQ_MKDIR), (uint64_t)mode, 0);

	ltfsmsg(AFS0037D, path);

	ret = priv->fsops->create(path, true, false, false, &dentry_handle, FSOPS_CTX(priv));
	if (ret == 0) {
		uid = _handle_uid(dentry_handle, priv);
		priv->fsops->close(dentry_handle, false, false, false, FSOPS_CTX(priv));
	}

	ltfs_request_trace(FUSE_REQ_EXIT(REQ_MKDIR), ret, uid);

	return errormap_fuse_error(ret);
}

int ltfs_fuse_truncate(const char *path, off_t length)
{
	struct ltfs_fuse_data *priv = fuse_get_context()->private_data;
	ltfs_file_id id;
	int ret;

	ltfs_request_trace(FUSE_REQ_ENTER(REQ_TRUNCATE), (uint64_t)length, 0);

	ltfsmsg(AFS0038D, path, (long long)length);

#ifdef __APPLE__
	/* A truncate by path is a write without an open: check the read-only
	 * flag when the FUSE layer does not. ftruncate goes through a handle
	 * that was opened for writing, so it was checked at open time. */
	ret = _ltfs_fuse_check_writable_path(path, priv);
	if (ret < 0) {
		ret = errormap_fuse_error(ret);
		ltfs_request_trace(FUSE_REQ_EXIT(REQ_TRUNCATE), ret, 0);
		return ret;
	}
#endif

	ret = priv->fsops->truncate_path(path, length, &id, FSOPS_CTX(priv));

	ltfs_request_trace(FUSE_REQ_EXIT(REQ_TRUNCATE), ret, id.uid);

	return errormap_fuse_error(ret);
}

int ltfs_fuse_ftruncate(const char *path, off_t length, struct fuse_file_info *fi)
{
	struct ltfs_fuse_data *priv = fuse_get_context()->private_data;
	struct ltfs_file_handle *file = FILEHANDLE_TO_STRUCT(fi->fh);
	int ret;

	ltfs_request_trace(FUSE_REQ_ENTER(REQ_FTRUNCATE), (uint64_t)length, 0);

	ltfsmsg(AFS0039D, _dentry_name(path, file->file_info), (long long) length);

	ret = priv->fsops->truncate(file->file_info->dentry_handle, length, FSOPS_CTX(priv));

	ltfs_request_trace(FUSE_REQ_EXIT(REQ_FTRUNCATE), ret,
					   _handle_uid(file->file_info->dentry_handle, priv));

	return errormap_fuse_error(ret);
}

#if defined(__APPLE__) && defined(UTIME_NOW) && defined(UTIME_OMIT)
/*
 * SETATTR on macFUSE.
 *
 * macFUSE delivers every attribute change (chmod, chown, truncate, utimes)
 * as one SETATTR request. When a filesystem does not implement setattr_x,
 * libfuse splits the request into the per-attribute operations above, but
 * that generic path calls utimens() only when both timestamps change: an
 * mtime-only update gets the current time as its atime, and an atime-only
 * update is dropped. The flag_utime_omit_ok path that fixes this on Linux
 * is not compiled into macFUSE (and the volicon module it stacks by default
 * clears the flag anyway). Handling SETATTR here lets the valid mask decide
 * exactly which attributes change.
 *
 * Once setattr_x exists libfuse no longer falls back to the generic path,
 * so every attribute macFUSE can send is covered: mode, uid/gid, size and
 * atime/mtime go to the handlers above. Creation, change and backup times
 * and the BSD flags have no place in the LTFS index; they are accepted
 * without effect, as the generic path did.
 *
 * The timestamps are handed to ltfs_fuse_utimens() as UTIME_OMIT /
 * UTIME_NOW markers, so this block needs the same macros as the marker
 * resolution there; without them macFUSE keeps its generic path.
 */

/* Valid-mask bits for "set the time to now", named FUSE_SET_ATTR_ATIME_NOW /
 * FUSE_SET_ATTR_MTIME_NOW in fuse_lowlevel.h, which fuse.h does not expose. */
#define _SETATTR_WANTS_ACCTIME_NOW(attr) ((attr)->valid & (1 << 7))
#define _SETATTR_WANTS_MODTIME_NOW(attr) ((attr)->valid & (1 << 8))

static int _ltfs_fuse_setattr_x(const char *path, struct setattr_x *attr, struct fuse_file_info *fi)
{
	bool wants_time = SETATTR_WANTS_ACCTIME(attr) || SETATTR_WANTS_MODTIME(attr) ||
		_SETATTR_WANTS_ACCTIME_NOW(attr) || _SETATTR_WANTS_MODTIME_NOW(attr);
	bool wants_path = SETATTR_WANTS_MODE(attr) || SETATTR_WANTS_UID(attr) ||
		SETATTR_WANTS_GID(attr) || wants_time;
	int ret = 0;

	/* Only the size can be changed through the file handle alone. libfuse
	 * hands a NULL path only to fsetattr_x, and only for a node that no
	 * longer has a name. */
	if (! path && (! fi || wants_path))
		return -ENOENT;

	if (SETATTR_WANTS_SIZE(attr)) {
		if (fi)
			ret = ltfs_fuse_ftruncate(path, attr->size, fi);
		else
			ret = ltfs_fuse_truncate(path, attr->size);
	}

	if (! ret && SETATTR_WANTS_MODE(attr))
		ret = ltfs_fuse_chmod(path, attr->mode);

	if (! ret && (SETATTR_WANTS_UID(attr) || SETATTR_WANTS_GID(attr)))
		ret = ltfs_fuse_chown(path,
							  SETATTR_WANTS_UID(attr) ? attr->uid : (uid_t) -1,
							  SETATTR_WANTS_GID(attr) ? attr->gid : (gid_t) -1);

	if (! ret && wants_time) {
		struct timespec ts[2];

		/* The kernel resolves UTIME_NOW before the request reaches us, so a
		 * requested time is a concrete value. Hand the pair to
		 * ltfs_fuse_utimens() with the UTIME_OMIT / UTIME_NOW markers it
		 * already resolves, so the time that was not requested keeps its
		 * stored value. */
		ts[0].tv_sec = 0;
		ts[0].tv_nsec = UTIME_OMIT;
		ts[1].tv_sec = 0;
		ts[1].tv_nsec = UTIME_OMIT;

		if (_SETATTR_WANTS_ACCTIME_NOW(attr))
			ts[0].tv_nsec = UTIME_NOW;
		else if (SETATTR_WANTS_ACCTIME(attr))
			ts[0] = attr->acctime;

		if (_SETATTR_WANTS_MODTIME_NOW(attr))
			ts[1].tv_nsec = UTIME_NOW;
		else if (SETATTR_WANTS_MODTIME(attr))
			ts[1] = attr->modtime;

		ret = ltfs_fuse_utimens(path, ts);
	}

	return ret;
}

int ltfs_fuse_setattr_x(const char *path, struct setattr_x *attr)
{
	return _ltfs_fuse_setattr_x(path, attr, NULL);
}

int ltfs_fuse_fsetattr_x(const char *path, struct setattr_x *attr, struct fuse_file_info *fi)
{
	return _ltfs_fuse_setattr_x(path, attr, fi);
}
#endif /* __APPLE__ && UTIME_NOW && UTIME_OMIT */

int ltfs_fuse_unlink(const char *path)
{
	struct ltfs_fuse_data *priv = fuse_get_context()->private_data;
	ltfs_file_id id;
	int ret;

	ltfs_request_trace(FUSE_REQ_ENTER(REQ_UNLINK), 0, 0);

	ltfsmsg(AFS0040D, path);

	ret = priv->fsops->unlink(path, &id, FSOPS_CTX(priv));

	ltfs_request_trace(FUSE_REQ_EXIT(REQ_UNLINK), ret, id.uid);

	return errormap_fuse_error(ret);
}

int ltfs_fuse_rmdir(const char *path)
{
	struct ltfs_fuse_data *priv = fuse_get_context()->private_data;
	ltfs_file_id id;
	int ret;

	ltfs_request_trace(FUSE_REQ_ENTER(REQ_RMDIR), 0, 0);

	ltfsmsg(AFS0041D, path);

	ret = priv->fsops->unlink(path, &id, FSOPS_CTX(priv));

 	ltfs_request_trace(FUSE_REQ_EXIT(REQ_RMDIR), ret, id.uid);

	return errormap_fuse_error(ret);
}

int ltfs_fuse_rename(const char *from, const char *to)
{
	struct ltfs_fuse_data *priv = fuse_get_context()->private_data;
	ltfs_file_id id;
	int ret;

	ltfs_request_trace(FUSE_REQ_ENTER(REQ_RENAME), 0, 0);

	ltfsmsg(AFS0042D, from, to);

	ret = priv->fsops->rename(from, to, &id, FSOPS_CTX(priv));

	ltfs_request_trace(FUSE_REQ_EXIT(REQ_RENAME), ret, id.uid);

	return errormap_fuse_error(ret);
}

int _ltfs_fuse_filldir(void *buf, const char *name, void *priv)
{
	int ret;
	char *new_name;
	fuse_fill_dir_t filler = priv;

	ret = pathname_unformat(name, &new_name);
	if (ret < 0) {
		ltfsmsg(AFS0023E, "unformat", ret);
		return ret;
	}

#ifdef __APPLE__
	free(new_name);

	ret = pathname_nfd_normalize(name, &new_name);
	if (ret < 0) {
		ltfsmsg(AFS0023E, "nfd", ret);
		return ret;
	}

	ret = filler(buf, new_name, NULL, 0);
#else
	ret = filler(buf, name, NULL, 0);
#endif

	free(new_name);
	if (ret)
		return -ENOBUFS;
	return 0;
}

int ltfs_fuse_readdir(const char *path, void *buf, fuse_fill_dir_t filler,
	off_t offset, struct fuse_file_info *fi)
{
	struct ltfs_fuse_data *priv = fuse_get_context()->private_data;
	struct ltfs_file_handle *file = FILEHANDLE_TO_STRUCT(fi->fh);
	int ret;

	ltfs_request_trace(FUSE_REQ_ENTER(REQ_READDIR), (uint64_t)offset, 0);

	ltfsmsg(AFS0043D, _dentry_name(path, file->file_info));

	if (filler(buf, ".",  NULL, 0)) {
		/* No buffer space */
		ltfsmsg(AFS0022D);
		return -ENOBUFS;
	}
	if (filler(buf, "..", NULL, 0)) {
		/* No buffer space */
		ltfsmsg(AFS0022D);
		return -ENOBUFS;
	}

	ret = priv->fsops->readdir(file->file_info->dentry_handle, buf, _ltfs_fuse_filldir,
							 filler, FSOPS_CTX(priv));

	ltfs_request_trace(FUSE_REQ_EXIT(REQ_READDIR), ret,
					   _handle_uid(file->file_info->dentry_handle, priv));

	return errormap_fuse_error(ret);
}

int ltfs_fuse_write(const char *path, const char *buf, size_t size, off_t offset, struct fuse_file_info *fi)
{
	struct ltfs_fuse_data *priv = fuse_get_context()->private_data;
	struct ltfs_file_handle *file = FILEHANDLE_TO_STRUCT(fi->fh);
	int ret;

	ltfs_request_trace(FUSE_REQ_ENTER(REQ_WRITE), (uint64_t)offset, (uint64_t)size);

	ltfsmsg(AFS0044D, _dentry_name(path, file->file_info), (long long)offset, size);

	ret = priv->fsops->write(file->file_info->dentry_handle, buf, size, offset, true, FSOPS_CTX(priv));

	if (ret == 0) {
		ltfs_mutex_lock(&file->lock);
		file->dirty = true;
		ltfs_mutex_unlock(&file->lock);

		ltfs_mutex_lock(&file->file_info->lock);
		file->file_info->write_index = true;
		ltfs_mutex_unlock(&file->file_info->lock);

		ltfs_request_trace(FUSE_REQ_EXIT(REQ_WRITE), (uint64_t)size,
						   _handle_uid(file->file_info->dentry_handle, priv));

		return size;
	} else {
		ltfs_request_trace(FUSE_REQ_EXIT(REQ_WRITE), (uint64_t)ret,
						   _handle_uid(file->file_info->dentry_handle, priv));
		return errormap_fuse_error(ret);
	}
}

int ltfs_fuse_read(const char *path, char *buf, size_t size, off_t offset, struct fuse_file_info *fi)
{
	struct ltfs_fuse_data *priv = fuse_get_context()->private_data;
	struct ltfs_file_handle *file = FILEHANDLE_TO_STRUCT(fi->fh);
	int ret;

	ltfs_request_trace(FUSE_REQ_ENTER(REQ_READ), (uint64_t)offset, (uint64_t)size);

	ltfsmsg(AFS0045D, _dentry_name(path, file->file_info), (long long)offset, size);

	ret = priv->fsops->read(file->file_info->dentry_handle, buf, size, offset, FSOPS_CTX(priv));

	ltfs_request_trace(FUSE_REQ_EXIT(REQ_READ), (uint64_t)ret,
					   _handle_uid(file->file_info->dentry_handle, priv));

	return errormap_fuse_error(ret);
}

#ifdef __APPLE__
int ltfs_fuse_setxattr(const char *path, const char *name, const char *value, size_t size,
	int flags, uint32_t position)
#else
int ltfs_fuse_setxattr(const char *path, const char *name, const char *value, size_t size,
	int flags)
#endif /* __APPLE__ */
{
	struct ltfs_fuse_data *priv = fuse_get_context()->private_data;
	ltfs_file_id id;
	int ret;

	/* The table in use has no such operation */
	if (! priv->fsops->setxattr)
		return -ENOSYS;

	ltfs_request_trace(FUSE_REQ_ENTER(REQ_SETXATTR), (uint64_t)size, 0);

	ltfsmsg(AFS0046D, path, name, size);

	/* position argument is only supported for resource forks
	 * on OS X, and we have no resource forks
	 * TODO: is it correct to behave this way?
	 */
#ifdef __APPLE__
	if (position) {
		/* Position argument must be zero */
		ltfsmsg(AFS0020E);
		ltfs_request_trace(FUSE_REQ_EXIT(REQ_SETXATTR), -EINVAL, 0);
		return -EINVAL;
	}
#endif /* __APPLE__ */

#ifdef __APPLE__
	/* Writing an attribute needs write permission on the file, as the
	 * kernel has it for every name space but security and system */
	ret = _ltfs_fuse_check_writable_path(path, priv);
	if (ret < 0) {
		ret = errormap_fuse_error(ret);
		ltfs_request_trace(FUSE_REQ_EXIT(REQ_SETXATTR), ret, 0);
		return ret;
	}
#endif

	ret = priv->fsops->setxattr(path, name, value, size, flags, &id, FSOPS_CTX(priv));

	ltfs_request_trace(FUSE_REQ_EXIT(REQ_SETXATTR), ret, id.uid);

	return errormap_fuse_error(ret);
}

#ifdef __APPLE__
int ltfs_fuse_getxattr(const char *path, const char *name, char *value, size_t size,
	uint32_t position)
#else
int ltfs_fuse_getxattr(const char *path, const char *name, char *value, size_t size)
#endif /* __APPLE__ */
{
	struct ltfs_fuse_data *priv = fuse_get_context()->private_data;
	ltfs_file_id id;
	int ret;

	/* The table in use has no such operation */
	if (! priv->fsops->getxattr)
		return -ENOSYS;

	ltfs_request_trace(FUSE_REQ_ENTER(REQ_GETXATTR), (uint64_t)size, 0);

	ltfsmsg(AFS0047D, path, name);

	/* position argument is only supported for resource forks
	 * on OS X, and we have no resource forks
	 * TODO: is it correct to behave this way?
	 */
#ifdef __APPLE__
	if (position) {
		/* Position argument must be zero */
		ltfsmsg(AFS0021E);
		ltfs_request_trace(FUSE_REQ_EXIT(REQ_GETXATTR), -EINVAL, 0);
		return -EINVAL;
	}
#else
	/* Short-circuit requests for system EAs to avoid mounting the same unnecessarily in
	 * library mode. */
	if (strstr(name, "system.") == name || strstr(name, "security.") == name) {
		ltfs_request_trace(FUSE_REQ_EXIT(REQ_GETXATTR), -LTFS_NO_XATTR, 0);
		return errormap_fuse_error(-LTFS_NO_XATTR);
	}
#endif /* __APPLE__ */

	ret = priv->fsops->getxattr(path, name, value, size, &id, FSOPS_CTX(priv));

	ltfs_request_trace(FUSE_REQ_EXIT(REQ_GETXATTR), ret, id.uid);

	return errormap_fuse_error(ret);
}

int ltfs_fuse_listxattr(const char *path, char *list, size_t size)
{
	struct ltfs_fuse_data *priv = fuse_get_context()->private_data;
	ltfs_file_id id;
	int ret;

	/* The table in use has no such operation */
	if (! priv->fsops->listxattr)
		return -ENOSYS;

	ltfs_request_trace(FUSE_REQ_ENTER(REQ_LISTXATTR), (uint64_t)size, 0);

	ltfsmsg(AFS0048D, path);

	ret = priv->fsops->listxattr(path, list, size, &id, FSOPS_CTX(priv));

	ltfs_request_trace(FUSE_REQ_EXIT(REQ_LISTXATTR), ret, id.uid);

	return errormap_fuse_error(ret);
}

int ltfs_fuse_removexattr(const char *path, const char *name)
{
	struct ltfs_fuse_data *priv = fuse_get_context()->private_data;
	ltfs_file_id id;
	int ret;

	/* The table in use has no such operation */
	if (! priv->fsops->removexattr)
		return -ENOSYS;

	ltfs_request_trace(FUSE_REQ_ENTER(REQ_REMOVEXATTR), 0, 0);

	ltfsmsg(AFS0049D, path, name);

#ifdef __APPLE__
	/* Removing an attribute needs write permission on the file, see
	 * ltfs_fuse_setxattr() */
	ret = _ltfs_fuse_check_writable_path(path, priv);
	if (ret < 0) {
		ret = errormap_fuse_error(ret);
		ltfs_request_trace(FUSE_REQ_EXIT(REQ_REMOVEXATTR), ret, 0);
		return ret;
	}
#endif

	ret = priv->fsops->removexattr(path, name, &id, FSOPS_CTX(priv));

	ltfs_request_trace(FUSE_REQ_EXIT(REQ_REMOVEXATTR), ret, id.uid);

	return errormap_fuse_error(ret);
}

/**
 * Mount the filesystem. This function assumes a volume has been
 * allocated and ltfs_mount has been called; it just does some secondary setup.
 */
void * ltfs_fuse_mount(struct fuse_conn_info *conn)
{
	struct ltfs_fuse_data *priv = fuse_get_context()->private_data;
	struct statvfs *stats = &priv->fs_stats;
	int ret;

	ltfs_request_trace(FUSE_REQ_ENTER(REQ_MOUNT), 0, 0);

	if (priv->tapelib) {
		/* The tree of a tape library: its library is open, and there is no volume here */
		ltfs_request_trace(FUSE_REQ_EXIT(REQ_MOUNT), 0, 0);
		return priv;
	}

	if (priv->in_tapelib) {
		/* The signal handler of a library child ends this loop. A signal that came
		 * before there was a loop is answered now. */
		priv->fuse = fuse_get_context()->fuse;
		if (priv->stop_asked)
			fuse_exit(priv->fuse);
	}

	if (priv->devname && (priv->device_closed || priv->pid_orig != getpid())) {
		/*
		 * Reopen device when it was closed before fuse_main() (macOS
		 * backgrounding, see #157) or when LTFS was forked in fuse_main().
		 * Backend must handle reopen correctly if it is needed.
		 * For example, iokit backend must handle reopen. But sg backend
		 * doesn't need handle reopen because file descriptor is took over to a child
		 * process.
		 * A metadata-only mount from an index file has no device to reopen.
		 */
		ret = ltfs_device_reopen(priv->devname, priv->data);
		if (ret < 0) {
			/*
			 * No request can be served without the device. Exit the FUSE
			 * loop so the volume does not stay mounted with every access
			 * failing on a dead handle. The destroy callback then runs
			 * against the closed device, which is safe: no request was
			 * served, so the volume is not dirty and the unmount path has
			 * nothing to write.
			 */
			ltfsmsg(AFS0150E, ret);
			fuse_exit(fuse_get_context()->fuse);
			ltfs_request_trace(FUSE_REQ_EXIT(REQ_MOUNT), ret, 0);
			return priv;
		}
		priv->device_closed = false;
	}

#ifndef mingw_PLATFORM
	/*
 	 * Open the I/O scheduler. It is mandatory for altfs operation.
 	 * If initialization fails, subsequent FS callbacks will return
 	 * -LTFS_IOSCHED_INIT so the user can detect the failure and unmount.
 	 */
	if (iosched_init(&priv->iosched_plugin, priv->data) < 0) {
		ltfsmsg(AFS0135E);
	}

	/* fill in fixed filesystem stats */
	stats->f_bsize = ltfs_get_blocksize(priv->data); /* Filesystem optimal transfer block size */

	/* Filesystem fragment size. Linux allows any f_frsize, whereas OS X (with MacFUSE) expects
	 * a power of 2 between 512 and 131072. */
#ifdef __APPLE__
	int nshift;

	if (stats->f_bsize > 131072)
		stats->f_frsize = 131072;
	else if (stats->f_bsize < 512)
		stats->f_frsize = 512;
	else {
		nshift = 0;
		stats->f_frsize = stats->f_bsize;
		while (stats->f_frsize != 1) {
			stats->f_frsize >>= 1;
			++nshift;
		}
		stats->f_frsize = 1 << nshift;
		if (stats->f_frsize < stats->f_bsize)
			stats->f_frsize <<= 1;
	}

	/* Having f_bsize different from f_frsize should technically be okay, but it
	 * seems that many (most?) programs don't understand the difference. So the only
	 * way to get consistent space usage results is to make them the same. */
	stats->f_bsize = stats->f_frsize;
#else
	stats->f_frsize = stats->f_bsize;
#endif /* __APPLE__ */

	stats->f_favail = 0;                               /* Ignored by FUSE */
	stats->f_flag = 0;                                 /* Ignored by FUSE */
	stats->f_fsid = LTFS_SUPER_MAGIC;                  /* Ignored by FUSE */
	stats->f_namemax = LTFS_FILENAME_MAX;

	ltfsmsg(AFS0025I);
#endif /* mingw_PLATFORM */

	/* Kick timer thread for sync by time */
	if (priv->sync_type == LTFS_SYNC_TIME)
		periodic_sync_thread_init(priv->sync_time, priv->data);

	ltfs_request_trace(FUSE_REQ_EXIT(REQ_MOUNT), (uint64_t)priv, 0);

	return priv;
}

/**
 * Unmount a filesystem. This function flushes all data to tape, makes the cartridge consistent,
 * closes the device, and frees the ltfs_volume field of the FUSE private data.
 */
void ltfs_fuse_umount(void *userdata)
{
	struct ltfs_fuse_data *priv = userdata;

	ltfs_request_trace(FUSE_REQ_ENTER(REQ_UNMOUNT), 0, 0);

#ifdef __linux__
	if (priv->tapelib) {
		/* The file system of the library is gone from the tree by now, and those of the
		 * volumes went with it */
		tapelib_stop(priv->tapelib);
		ltfs_request_trace(FUSE_REQ_EXIT(REQ_UNMOUNT), 0, 0);
		return;
	}
#endif

	/* Nothing to end any more: a signal from here on has no effect (library child) */
	priv->fuse = NULL;

	if (periodic_sync_thread_initialized(priv->data))
		periodic_sync_thread_destroy(priv->data);

	/*
	 * Destroy the I/O scheduler, if one has been specified by the user.
	 * Please note that when we run in library mode the I/O scheduler
	 * is destroyed individually for each mounted volume.
	 */
	priv->fsops->flush(NULL, true, FSOPS_CTX(priv));
	if (iosched_initialized(priv->data))
		iosched_destroy(priv->data);

	if (kmi_initialized(priv->data))
		kmi_destroy(priv->data);

	ltfs_set_commit_message_reason(SYNC_UNMOUNT, priv->data);
	ltfs_unmount(SYNC_UNMOUNT, priv->data);

	ltfs_request_trace(FUSE_REQ_EXIT(REQ_UNMOUNT), 0, 0);
}

int ltfs_fuse_symlink(const char* to, const char* from)
{
	struct ltfs_fuse_data *priv = fuse_get_context()->private_data;
	ltfs_file_id id;
	int ret;

	/* The table in use has no such operation */
	if (! priv->fsops->symlink_path)
		return -ENOSYS;

	ltfs_request_trace(FUSE_REQ_ENTER(REQ_SYMLINK), 0, 0);

	ret = priv->fsops->symlink_path(to, from, &id, FSOPS_CTX(priv));

	ltfs_request_trace(FUSE_REQ_EXIT(REQ_SYMLINK), ret, id.uid);

	return errormap_fuse_error(ret);
}

int ltfs_fuse_readlink(const char* path, char* buf, size_t size)
{
	struct ltfs_fuse_data *priv = fuse_get_context()->private_data;
	ltfs_file_id id;
	int ret;

	/* The table in use has no such operation */
	if (! priv->fsops->readlink_path)
		return -ENOSYS;

	ltfs_request_trace(FUSE_REQ_ENTER(REQ_READLINK), (uint64_t)size, 0);

	ret = priv->fsops->readlink_path(path, buf, size, &id, FSOPS_CTX(priv));

	ltfs_request_trace(FUSE_REQ_EXIT(REQ_READLINK), ret, id.uid);

	return errormap_fuse_error(ret);
}

struct fuse_operations ltfs_ops = {
	.init        = ltfs_fuse_mount,
	.destroy     = ltfs_fuse_umount,
	.getattr     = ltfs_fuse_getattr,
	.fgetattr    = ltfs_fuse_fgetattr,
	.access      = ltfs_fuse_access,
	.statfs      = ltfs_fuse_statfs,
	.open        = ltfs_fuse_open,
	.release     = ltfs_fuse_release,
	.fsync       = ltfs_fuse_fsync,
	.flush       = ltfs_fuse_flush,
	.utimens     = ltfs_fuse_utimens,
	.chmod       = ltfs_fuse_chmod,
	.chown       = ltfs_fuse_chown,
	.create      = ltfs_fuse_create,
	.truncate    = ltfs_fuse_truncate,
	.ftruncate   = ltfs_fuse_ftruncate,
	.unlink      = ltfs_fuse_unlink,
	.rename      = ltfs_fuse_rename,
	.mkdir       = ltfs_fuse_mkdir,
	.rmdir       = ltfs_fuse_rmdir,
	.opendir     = ltfs_fuse_opendir,
	.readdir     = ltfs_fuse_readdir,
	.releasedir  = ltfs_fuse_releasedir,
	.fsyncdir    = ltfs_fuse_fsyncdir,
	.write       = ltfs_fuse_write,
	.read        = ltfs_fuse_read,
	.setxattr    = ltfs_fuse_setxattr,
	.getxattr    = ltfs_fuse_getxattr,
	.listxattr   = ltfs_fuse_listxattr,
	.removexattr = ltfs_fuse_removexattr,
	.symlink     = ltfs_fuse_symlink,
	.readlink    = ltfs_fuse_readlink,
#if defined(__APPLE__) && defined(UTIME_NOW) && defined(UTIME_OMIT)
	/* macFUSE: take every SETATTR so partial timestamp updates are applied
	 * as requested (see _ltfs_fuse_setattr_x). */
	.setattr_x   = ltfs_fuse_setattr_x,
	.fsetattr_x  = ltfs_fuse_fsetattr_x,
#endif
#if FUSE_VERSION >= 28
	.flag_nullpath_ok = 1,
#endif
#if FUSE_VERSION >= 29 && defined(UTIME_NOW) && defined(UTIME_OMIT)
	/* Ask the kernel to pass UTIME_NOW/UTIME_OMIT markers through to
	 * ltfs_fuse_utimens() instead of dropping partial updates. */
	.flag_utime_omit_ok = 1,
#endif
};
