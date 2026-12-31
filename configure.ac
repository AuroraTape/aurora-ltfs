;;
;;
;;  OA_Copyright_BEGIN
;;
;;
;;  Copyright 2010, 2021 IBM Corp. All rights reserved.
;;  Copyright 2026,      Aurora Tape Project contributors. All rights reserved.
;;
;;  Redistribution and use in source and binary forms, with or without
;;   modification, are permitted provided that the following conditions
;;  are met:
;;  1. Redistributions of source code must retain the above copyright
;;     notice, this list of conditions and the following disclaimer.
;;  2. Redistributions in binary form must reproduce the above copyright
;;     notice, this list of conditions and the following disclaimer in the
;;  documentation and/or other materials provided with the distribution.
;;  3. Neither the name of the copyright holder nor the names of its
;;     contributors may be used to endorse or promote products derived from
;;     this software without specific prior written permission.
;;
;;  THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS ``AS IS''
;;  AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
;;  IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
;;  ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE
;;  LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
;;  CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
;;  SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
;;  INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
;;  CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
;;  ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
;;  POSSIBILITY OF SUCH DAMAGE.
;;
;;
;;  OA_Copyright_END
;;

dnl
dnl LTFS configure.ac.
dnl
AC_INIT([Aurora LTFS], m4_esyscmd_s([sh build-aux/git-version.sh]), [])
AC_CONFIG_SRCDIR([src/cmd/altfs/altfs.c])
AC_CONFIG_AUX_DIR([build-aux])
AC_CONFIG_MACRO_DIRS([m4])
AC_CANONICAL_HOST
AC_CANONICAL_BUILD
AC_CANONICAL_TARGET
AM_INIT_AUTOMAKE([-Wall -Werror foreign subdir-objects])
AC_PROG_CC
AC_USE_SYSTEM_EXTENSIONS
AM_PROG_AR
LT_INIT

dnl
dnl Detecting OS
dnl
host_linux=no
host_mac=no
host_freebsd=no
host_netbsd=no

case "${host_os}" in
    linux*)
        host_linux=yes
        ;;
    darwin*)
        host_mac=yes
        ;;
    freebsd*)
        host_freebsd=yes
        ;;
    netbsd*)
        host_netbsd=yes
        ;;
    *)
        AC_MSG_ERROR(["OS $host_os is not supported"])
        ;;
esac

dnl
dnl Handle --enable-debug (default:no)
dnl
AC_MSG_CHECKING([whether to compile in debug mode])
AC_ARG_ENABLE([debug],
    [AS_HELP_STRING([--enable-debug],[compile with extra debugging output])],
    [use_debug=$enableval],
    [use_debug=no]
)
AC_MSG_RESULT([$use_debug])

dnl
dnl Handle --enable-message-checker (default:no)
dnl
AC_MSG_CHECKING([whether to compile in message checking mode])
AC_ARG_ENABLE([message-checker],
    [AS_HELP_STRING([--enable-message-checker],[compile in message checking mode (may be binary is defunct)])],
    [use_msg_check=$enableval],
    [use_msg_check=no]
)
AC_MSG_RESULT([$use_msg_check])

dnl
dnl Handle --enable-test-hooks (default:no)
dnl
AC_MSG_CHECKING([whether to compile in test hooks])
AC_ARG_ENABLE([test-hooks],
    [AS_HELP_STRING([--enable-test-hooks],[compile in test hooks such as fault injection (not for production builds)])],
    [use_test_hooks=$enableval],
    [use_test_hooks=no]
)
AC_MSG_RESULT([$use_test_hooks])
if test "x${use_test_hooks}" = "xyes"
then
    AC_DEFINE([ENABLE_TEST_HOOKS], [1], [Define to 1 to compile in test hooks])
fi

dnl
dnl Check for warning treatment
dnl
AC_MSG_CHECKING([enable warnings as errors])
AC_ARG_ENABLE([warning-as-error],
    [AS_HELP_STRING([--enable-warning-as-error],[Treates warnings as errors])],
    [warning_as_error=$enableval],
    [warning_as_error=no]
)
AC_MSG_RESULT([$warning_as_error])

dnl
dnl Directory for the systemd unit (Linux only).
dnl The default follows --prefix so that an unprivileged "make install" and
dnl "make distcheck" work; packages built with --prefix=/usr get the
dnl standard /usr/lib/systemd/system.
dnl
AC_MSG_CHECKING([directory for the systemd unit])
AC_ARG_WITH([systemdsystemunitdir],
    [AS_HELP_STRING([--with-systemdsystemunitdir=DIR],[directory for the systemd unit file (default: PREFIX/lib/systemd/system)])],
    [systemdsystemunitdir=$withval],
    [systemdsystemunitdir='${prefix}/lib/systemd/system']
)
AC_MSG_RESULT([$systemdsystemunitdir])
AC_SUBST([systemdsystemunitdir])

AC_MSG_CHECKING([where to install the sysusers.d file])
AC_ARG_WITH([sysusersdir],
    [AS_HELP_STRING([--with-sysusersdir=DIR],[directory for the sysusers.d file of the altfs user (default: PREFIX/lib/sysusers.d)])],
    [sysusersdir=$withval],
    [sysusersdir='${prefix}/lib/sysusers.d']
)
AC_MSG_RESULT([$sysusersdir])
AC_SUBST([sysusersdir])

dnl
dnl Handle --enable-fast (default:no)
dnl
AC_MSG_CHECKING([whether to enable optimizations])
AC_ARG_ENABLE([fast],
    [AS_HELP_STRING([--enable-fast],[compile with optimization enabled])],
    [use_fast=$enableval],
    [use_fast=no]
)
AC_MSG_RESULT([$use_fast])

if test "x${use_fast}" != "xno"
then
    if test "x${use_debug}" != "xno"
    then
        AC_MSG_ERROR([Cannot specify --enable-fast and --enable-debug at the same time.])
    fi
fi

dnl
dnl Handle --enable-livelink (default:yes)
dnl
AC_MSG_CHECKING([whether to enable livelink mode support [default=yes] ])
AC_ARG_ENABLE([livelink],
    [AS_HELP_STRING([--enable-livelink],[compile with livelink mode support [default=yes]])],
    [livelink=$enableval],
    [livelink=yes]
)
AC_MSG_RESULT([$livelink])

dnl
dnl Handle --enable-new-locking (default: yes)
dnl
AC_MSG_CHECKING([whether to enable new locking system or not])
AC_ARG_ENABLE([new-locking],
    [AS_HELP_STRING([--enable-new-locking],[Use new locking system or not])],
    [use_new_locking=$enableval],
    [use_new_locking=yes]
)
AC_MSG_RESULT([$use_new_locking])

dnl
dnl Handle --enable-buggy-ifs (default:no, Linux/MacOS Only)
dnl
AC_MSG_CHECKING([whether to enable handling of buggy I/Fs or not (Linux/MacOS Only)])
AC_ARG_ENABLE([buggy_ifs],
    [AS_HELP_STRING([--enable-buggy-ifs],[Support handling of buggy I/Fs for tape drivers])],
    [buggy_ifs=$enableval],
    [buggy_ifs=no]
)
AC_MSG_RESULT([$buggy_ifs])

dnl
dnl Handle --enable-xml-indent (default:no)
dnl
AC_MSG_CHECKING([whether to enable xml indentation for index])
AC_ARG_ENABLE([xml_indent],
    [AS_HELP_STRING([--enable-xml-indent],[Enable XML indentation for index])],
    [xml_indent=$enableval],
    [xml_indent=no]
)
AC_MSG_RESULT([$xml_indent])

dnl
dnl Handle --enable-xml-null-encoding-as-utf8 (default:no)
dnl libxml2 2.12.5 (RHEL 10) does not report the encoding of a document at its
dnl root element, where the label and index parsers check it (#351)
dnl
AC_MSG_CHECKING([whether to take an XML encoding that libxml2 does not report as UTF-8])
AC_ARG_ENABLE([xml_null_encoding_as_utf8],
    [AS_HELP_STRING([--enable-xml-null-encoding-as-utf8],[Take the encoding of a label or index as UTF-8 when libxml2 does not report it (needed with libxml2 2.12.5, RHEL 10)])],
    [xml_null_encoding_as_utf8=$enableval],
    [xml_null_encoding_as_utf8=no]
)
AC_MSG_RESULT([$xml_null_encoding_as_utf8])
if test "x${xml_null_encoding_as_utf8}" = "xyes"
then
    AC_DEFINE([XML_NULL_ENCODING_AS_UTF8], [1], [Define to 1 to take an XML encoding that libxml2 does not report as UTF-8])
fi

dnl
dnl Handle extra compile flags for tape driver
dnl
if test "x${buggy_ifs}" = "xyes"
then
    if test "x${host_linux}" = "xyes"
    then
        AM_EXTRA_CPPFLAGS="${AM_EXTRA_CPPFLAGS} -DSUPPORT_BUGGY_IFS"
        AC_ARG_VAR([buggy_ifs], [compile with SUPPORT_BUGGY_IFS enabled])
    fi
    if test "x${host_mac}" = "xyes"
    then
        AM_EXTRA_CPPFLAGS="${AM_EXTRA_CPPFLAGS} -DSUPPORT_BUGGY_IFS"
        AC_ARG_VAR([buggy_ifs], [compile with SUPPORT_BUGGY_IFS enabled])
    fi
fi

dnl
dnl Handle default backends
dnl
if test -z "$DEFAULT_TAPE"
then
    if test "x${host_linux}" = "xyes"
    then
        DEFAULT_TAPE=sg
    fi
    if test "x${host_mac}" = "xyes"
    then
        DEFAULT_TAPE=iokit
    fi
    if test "x${host_freebsd}" = "xyes"
    then
        DEFAULT_TAPE=cam
    fi
    if test "x${host_netbsd}" = "xyes"
    then
        DEFAULT_TAPE=scsipi-ibmtape
    fi
fi

if test -z "$DEFAULT_IOSCHED" ; then
    DEFAULT_IOSCHED=unified
fi

if test -z "$DEFAULT_KMI" ; then
    DEFAULT_KMI=none
fi

if test -z "$DEFAULT_CHANGER" ; then
    DEFAULT_CHANGER=file
fi

AC_ARG_VAR([DEFAULT_TAPE], [default tape device plugin, e.g. sg])
AC_ARG_VAR([DEFAULT_IOSCHED], [default I/O scheduler plugin, e.g. unified])
AC_ARG_VAR([DEFAULT_KMI], [default key manager interface plugin, e.g. none])
AC_ARG_VAR([DEFAULT_CHANGER], [default medium changer plugin, e.g. file])

dnl
dnl Check for pkg-config
dnl
PKG_PROG_PKG_CONFIG
if test -z "$PKG_CONFIG"
then
    AC_MSG_ERROR([pkg-config was not found])
fi

dnl
dnl Check for genrb
dnl
AC_PATH_PROG(GENRB, genrb, no)
if test "x${GENRB}" = "xno"
then
    AC_MSG_ERROR([genrb was not found])
fi

dnl
dnl Check for pkgdata
dnl
AC_PATH_PROG(PKGDATA, pkgdata, no)
if test "x${PKGDATA}" = "xno"
then
    AC_MSG_ERROR([pkgdata was not found])
fi

dnl
dnl Check for docbook2man (optional, for rebuilding man pages from SGML)
dnl
AC_PATH_PROG(DOCBOOK2MAN, docbook2man, no)
AM_CONDITIONAL([HAVE_DOCBOOK2MAN], [test "x${DOCBOOK2MAN}" != "xno"])

dnl
dnl Check for FUSE, libuuid, and libxml2
dnl
PKG_CHECK_MODULES([FUSE_MODULE], [fuse >= 2.6.0])
PKG_CHECK_MODULES([LIBXML2_MODULE], [libxml-2.0 >= 2.6.16])
dnl libxml2 2.12.5 is known to hide the encoding at the root element, 2.12.10 to
dnl report it (#351); the releases in between were not tried
if test "x${xml_null_encoding_as_utf8}" != "xyes" && \
   $PKG_CONFIG --atleast-version=2.12.0 libxml-2.0 && \
   ! $PKG_CONFIG --atleast-version=2.12.10 libxml-2.0
then
    libxml2_version=`$PKG_CONFIG --modversion libxml-2.0`
    AC_MSG_WARN([libxml2 ${libxml2_version} may not report the encoding of a label or index where it is checked: if no index can be read (ALX0025E), configure with --enable-xml-null-encoding-as-utf8])
fi

if test "x${host_mac}" = "xyes"
then
    PKG_CHECK_MODULES([UUID_MODULE], [uuid >= 1.6])
else
    PKG_CHECK_MODULES([UUID_MODULE], [uuid >= 1.36])
fi

dnl
dnl Check for pthreads and clock_gettime
dnl
AC_CHECK_LIB(pthread, pthread_create,,
    [AC_MSG_ERROR([required library pthread missing])])

if test "x${host_mac}" = "xno"
then
    AC_CHECK_LIB(rt, clock_gettime,,
        [AC_MSG_ERROR([required library rt missing])])
fi

dnl
dnl Check for libcam, libbsdxml (expat), libmt and libexecinfo on FreeBSD
dnl
if test "x${host_freebsd}" = "xyes"
then
    AC_CHECK_LIB(cam, cam_open_device,,
        [AC_MSG_ERROR([required library cam missing])])
    AC_CHECK_LIB(bsdxml, XML_ParserCreate,,
        [AC_MSG_ERROR([required library bsdxml missing])])
    AC_CHECK_LIB(mt, mt_status_free,,
        [AC_MSG_ERROR([required library mt missing])])
    AC_CHECK_LIB(execinfo, backtrace,,
        [AC_MSG_ERROR([required library execinfo missing])])

fi

dnl
dnl Check for libexecinfo on NetBSD
dnl
if test "x${host_netbsd}" = "xyes"
then
    AC_CHECK_LIB(execinfo, backtrace,,
        [AC_MSG_ERROR([required library execinfo missing])])

fi

dnl
dnl Check for ICU
dnl
dnl icu-uc must be requested explicitly: the code uses common-API symbols
dnl (ucnv_*, u_str*, unorm2_*) that live in libicuuc, and linkers that do
dnl not follow DT_NEEDED for symbol resolution (e.g. lld on FreeBSD) fail
dnl when only -licui18n is on the command line.
PKG_CHECK_EXISTS([icu-i18n],
    [PKG_CHECK_MODULES([ICU_MODULE], [icu-i18n icu-uc])],
    [PKG_CHECK_MODULES([ICU_MODULE], [icu-uc >= 0.21])])

AC_MSG_CHECKING([for using ICU6x (unorm2) functions forcibly])
AC_ARG_ENABLE([icu_6x],
    [AS_HELP_STRING([--enable-icu-6x],[Force to use ICU6x (unorm2) functions])],
    [icu_6x=$enableval],
    [icu_6x=no]
)
AC_MSG_RESULT([$icu_6x])

if test "x${icu_6x}" = "xyes"
then
    AM_EXTRA_CPPFLAGS="${AM_EXTRA_CPPFLAGS} -D USE_UNORM2"
else
    save_CFLAGS="$CFLAGS"
    CFLAGS="$CFLAGS $ICU_MODULE_CFLAGS"
    AC_CHECK_HEADER([unicode/unorm2.h],
        [AM_EXTRA_CPPFLAGS="${AM_EXTRA_CPPFLAGS} -D USE_UNORM2"])
    CFLAGS="$save_CFLAGS"
fi

dnl
dnl Check for headers, types, structures, compiler characteristics
dnl
AC_CHECK_HEADERS([fcntl.h limits.h stddef.h stdint.h stdlib.h string.h sys/ioctl.h sys/mount.h sys/time.h termios.h unistd.h sys/sysctl.h])
AC_HEADER_STDBOOL
AC_TYPE_MODE_T
AC_TYPE_OFF_T
AC_TYPE_SIZE_T
AC_TYPE_SSIZE_T
AC_TYPE_UINT8_T
AC_TYPE_UINT16_T
AC_TYPE_UINT32_T
AC_TYPE_UINT64_T
AC_CHECK_SIZEOF([time_t])
AC_STRUCT_ST_BLOCKS
AC_CHECK_MEMBERS([struct stat.st_blksize])
AC_CHECK_MEMBERS([struct stat.st_rdev])
AC_C_INLINE

dnl
dnl Check for library functions
dnl
AC_FUNC_MALLOC
#AC_FUNC_MKTIME
AC_FUNC_STRNLEN
AC_CHECK_FUNCS([bzero memchr memset mkdir rmdir strcasecmp strdup strerror strndup strrchr strstr])

dnl
dnl Check xmlTextReaderSetup is existed
dnl
AC_CHECK_FUNC([xmlTextReaderSetup], [AC_DEFINE(HAVE_XML_READER_SETUP, [1], [Define to 1 if you have xmlTextReaderSetup])], [])
if test "x$ac_cv_func_xmlTextReaderSetup" = "xno"; then
   AC_CHECK_LIB(xml2, xmlTextReaderSetup, [AC_DEFINE(HAVE_XML_READER_SETUP, [1], [Define to 1 if you have xmlTextReaderSetup])], [])
fi

dnl
dnl Check XML_PARSE_HUGE is defined
dnl
SAVE_CFLAGS=$CFLAGS
CFLAGS="$CFLAGS ${LIBXML2_MODULE_CFLAGS}"
AC_MSG_CHECKING(for XML_PARSE_HUGE)
AC_CACHE_VAL(ac_cv_xml_huge,
   AC_COMPILE_IFELSE(
	[AC_LANG_PROGRAM([#include <libxml/parser.h>],
		   [int foo = XML_PARSE_HUGE; return 0;])],
	[ac_cv_xml_huge=yes],
	[ac_cv_xml_huge=no]
   ))
AC_MSG_RESULT($ac_cv_xml_huge)
CFLAGS="$SAVE_CFLAGS"

if test "x$ac_cv_xml_huge" = "xyes"; then
   AC_DEFINE(HAVE_XML_PARSE_HUGE, [1], [Define to 1 if you have XML_PARSE_HUGE])
fi

AC_MSG_CHECKING([if compiling with clang])

AC_COMPILE_IFELSE(
[AC_LANG_PROGRAM([], [[
#ifndef __clang__
    not clang
#endif
]])],
[CLANG=yes], [CLANG=no])

AC_MSG_RESULT([$CLANG])

dnl
dnl Update flags
dnl Sets CFLAGS to force optimization and debugging options, which isn't quite kosher
dnl
AM_CPPFLAGS="-D_GNU_SOURCE -I\$(top_srcdir)/src -DLTFS_CONFIG_FILE='\"${sysconfdir}/altfs.conf\"' -DLTFS_BASE_DIR='\"${prefix}\"'"
AM_CFLAGS="-Wall -Wsign-compare -fsigned-char ${FUSE_MODULE_CFLAGS} ${UUID_MODULE_CFLAGS} ${LIBXML2_MODULE_CFLAGS} ${ICU_MODULE_CFLAGS} "

if test "x$use_fast" = "xyes"
then
    OPT_FLAGS="-D_FORTIFY_SOURCE=2 -O2 -g -fno-strict-aliasing"
else
    OPT_FLAGS="-D_FORTIFY_SOURCE=0 -O0 -ggdb"
    if test "x$CLANG" = 'xno'
    then
        AM_CFLAGS="${AM_CFLAGS} -fkeep-inline-functions -rdynamic"
    fi
    if test "x$use_debug" = "xyes"
    then
        AM_CPPFLAGS="${AM_CPPFLAGS} -DDEBUG -DTRACE"
    fi
fi

if test "x$use_msg_check" = "xyes"
then
    AM_CPPFLAGS="${AM_CPPFLAGS} -DMSG_CHECK"
fi

if test "x$warning_as_error" = "xyes"
then
    AM_CFLAGS="${AM_CFLAGS} -Werror"
fi

if test "x$use_new_locking" = "xyes"
then
    AM_CPPFLAGS="${AM_CPPFLAGS} -DUSE_NEW_LOCKING"
fi

if test "x$livelink" = "xno"
then
    AM_CPPFLAGS="${AM_CPPFLAGS} -DPOSIXLINK_ONLY"
fi

if test "x$livelink" = "xno"
then
    AM_CPPFLAGS="${AM_CPPFLAGS} -DPOSIXLINK_ONLY"
fi

if test "x$xml_indent" = "xyes"
then
    AM_CPPFLAGS="${AM_CPPFLAGS} -DINDENT_INDEXES"
fi

dnl
dnl Specify CPU specific optimizer options for CRC calculation
dnl
AC_MSG_CHECKING([for SSE4.2])
CRC_OPTIMIZE="-O2"

if test "x$GCC" = 'xyes' -a "x$CLANG" = 'xno'
then
    GCC_VERSION=`$CC -dumpversion`
    GCC_VERSION_MAJOR=$(echo $GCC_VERSION | cut -d'.' -f1)
    GCC_VERSION_MINOR=$(echo $GCC_VERSION | cut -d'.' -f2)
    SSE42=no

    if test ${GCC_VERSION_MAJOR} -ge 4 -a ${GCC_VERSION_MINOR} -ge 3
    then
        SSE42=yes
    fi

    if test ${GCC_VERSION_MAJOR} -ge 8 -a ${GCC_VERSION_MINOR} -ge 0 -a "x$warning_as_error" = "xyes"
    then
        AM_CFLAGS="${AM_CFLAGS} -Wno-stringop-truncation"
    fi

    if test "x${SSE42}" = "xyes"
    then
        case x"$target_cpu" in
            xx86_64 | xamd64)
                AC_MSG_RESULT([yes, x86_64])
                CRC_OPTIMIZE="-msse4.2 -O2 -D__SSE42__"
                ;;
            xi*86)
                AC_MSG_RESULT([yes, x86])
                CRC_OPTIMIZE="-msse4.2 -O2 -D__SSE42__"
                ;;
            *)
                AC_MSG_RESULT([no, unsupported cpu])
                ;;
        esac
    else
        AC_MSG_RESULT([no, gcc version])
    fi
elif test "x$CLANG" = 'xyes'
then
    case x"$target_cpu" in
        xx86_64 | xamd64)
            AC_MSG_RESULT([yes, x86_64])
            CRC_OPTIMIZE="-msse4.2 -O2 -D__SSE42__"
            ;;
        xi*86)
            AC_MSG_RESULT([yes, x86])
            CRC_OPTIMIZE="-msse4.2 -O2 -D__SSE42__"
            ;;
        *)
            AC_MSG_RESULT([no, unsupported cpu $target_cpu])
            ;;
    esac
else
    AC_MSG_RESULT([no, non-gcc])
fi

dnl
dnl Configure standard options
dnl
if test -x /usr/local/bin/gsed
then
    SED='gsed'
else
    SED='sed'
fi

if test "x${host_mac}" = "xno"
then
    MODULE_CHECK_LD='-Wl,--no-undefined,--as-needed'
fi

dnl On the BSDs dlopen(3) lives in libc; only glibc needs -ldl.
if test "x${host_linux}" = "xyes"
then
    AM_LDFLAGS="${AM_LDFLAGS} -ldl"
fi

AM_CFLAGS=`echo ${AM_CFLAGS} | ${SED} 's|-D_FORTIFY_SOURCE=. ||g'`
AM_LDFLAGS="${AM_LDFLAGS} ${MODULE_CHECK_LD} ${FUSE_MODULE_LIBS} ${UUID_MODULE_LIBS} ${LIBXML2_MODULE_LIBS} ${ICU_MODULE_LIBS} "
CFLAGS="${CFLAGS} ${OPT_FLAGS}"

dnl
dnl Define options
dnl
AM_CONDITIONAL([PLATFORM_LINUX], [test "x${host_linux}" = "xyes"])
AM_CONDITIONAL([PLATFORM_MAC], [test "x${host_mac}" = "xyes"])
AM_CONDITIONAL([PLATFORM_FREEBSD], [test "x${host_freebsd}" = "xyes"])
AM_CONDITIONAL([PLATFORM_NETBSD], [test "x${host_netbsd}" = "xyes"])
AM_CONDITIONAL([CHK_MESSAGE], [test "x${use_msg_check}" = "xyes"])
AM_CONDITIONAL([OSS], [true])

AC_SUBST(CFLAGS)
AC_SUBST(CRC_OPTIMIZE)
AC_SUBST(AM_CPPFLAGS)
AC_SUBST(AM_EXTRA_CPPFLAGS)
AC_SUBST(AM_CFLAGS)
AC_SUBST(AM_LDFLAGS)

dnl
dnl Output files
dnl
AC_CONFIG_HEADERS([config.h])
AC_CONFIG_FILES([
    Makefile
    messages/Makefile
    conf/Makefile
    man/Makefile
    init.d/Makefile
    src/Makefile
    src/libltfs/Makefile
    src/libaltfschanger/Makefile
    src/tape_drivers/generic/file/Makefile
    src/tape_drivers/generic/itdtimg/Makefile
    src/tape_drivers/linux/sg/Makefile
    src/tape_drivers/osx/iokit/Makefile
    src/tape_drivers/freebsd/cam/Makefile
    src/tape_drivers/netbsd/scsipi-ibmtape/Makefile
    src/changer_drivers/generic/file/Makefile
    src/iosched/Makefile
    src/kmi/Makefile
    src/cmd/altfs/Makefile
    src/cmd/mkaltfs/Makefile
    src/cmd/altfsck/Makefile
    src/cmd/altfsindextool/Makefile
    src/cmd/altfs_ordered_copy/Makefile
    src/cmd/altfsctl/Makefile
    contrib/altfschanger/Makefile
    altfs.pc:altfs.pc.in
])

AC_OUTPUT
