#
#
#  OA_Copyright_BEGIN
#
#
#  Copyright 2010, 2020 IBM Corp. All rights reserved.
#  Copyright 2026,      Aurora Tape Project contributors. All rights reserved.
#
#  Redistribution and use in source and binary forms, with or without
#   modification, are permitted provided that the following conditions
#  are met:
#  1. Redistributions of source code must retain the above copyright
#     notice, this list of conditions and the following disclaimer.
#  2. Redistributions in binary form must reproduce the above copyright
#     notice, this list of conditions and the following disclaimer in the
#  documentation and/or other materials provided with the distribution.
#  3. Neither the name of the copyright holder nor the names of its
#     contributors may be used to endorse or promote products derived from
#     this software without specific prior written permission.
#
#  THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS ``AS IS''
#  AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
#  IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
#  ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE
#  LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
#  CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
#  SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
#  INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
#  CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
#  ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
#  POSSIBILITY OF SUCH DAMAGE.
#
#
#  OA_Copyright_END
#

lib_LTLIBRARIES = libaltfs.la

libaltfs_la_SOURCES = \
	ltfs.c \
	ltfs_internal.c \
	index_cache.c \
	condition.c \
	volume_fsops.c \
	volume_fsops_raw.c \
	ltfs_check.c \
	fs.c \
	xml_common.c \
	xml_writer.c \
	xml_reader.c \
	xml_writer_libltfs.c \
	xml_reader_libltfs.c \
	label.c \
	base64.c \
	tape.c \
	iosched.c \
	dcache.c \
	kmi.c \
	pathname.c \
	index_criteria.c \
	xattr.c \
	ltfslogging.c \
	ltfstrace.c \
	ltfs_thread.c \
	config_file.c \
	plugin.c \
	periodic_sync.c \
	inc_journal.c \
	arch/uuid_internal.c \
	arch/filename_handling.c \
	arch/time_internal.c \
	arch/arch_info.c \
	arch/errormap.c

libaltfs_la_DEPENDENCIES = \
	../../messages/liblc_dat.la \
	../../messages/liblg_dat.la \
	../../messages/libli_dat.la \
	../../messages/liblb_dat.la \
	../../messages/liblp_dat.la \
	../../messages/liblf_dat.la \
	../../messages/liblj_dat.la \
	../../messages/liblx_dat.la \
	../../messages/libei_dat.la \
	../../messages/libed_dat.la \
	../../messages/libtape_common_dat.la
libaltfs_la_LIBADD =
libaltfs_la_CPPFLAGS = @AM_CPPFLAGS@ @AM_EXTRA_CPPFLAGS@ @AM_EXTRA_CPPFLAGS@ -I ..
libaltfs_la_LDFLAGS = -version-info 0:0:0 @AM_LDFLAGS@ \
	../../messages/liblc_dat.la \
	../../messages/liblg_dat.la \
	../../messages/libli_dat.la \
	../../messages/liblb_dat.la \
	../../messages/liblp_dat.la \
	../../messages/liblf_dat.la \
	../../messages/liblj_dat.la \
	../../messages/liblx_dat.la \
	../../messages/libei_dat.la \
	../../messages/libed_dat.la \
	../../messages/libtape_common_dat.la

