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
*/

#ifndef __ltfslogging_h
#define __ltfslogging_h

#ifdef __cplusplus
extern "C" {
#endif

#include <stdio.h>
#include <stdbool.h>
#include <inttypes.h>

enum ltfs_log_levels {
	LTFS_NONE  = -1, /* Don't print any log (special use for mkltfs/ltfsck) */
	LTFS_ERR    = 0,  /* Fatal error or operation failed unexpectedly */
	LTFS_WARN   = 1,  /* Unexpected condition, but the program can continue */
	LTFS_INFO   = 2,  /* Helpful message */
	LTFS_DEBUG  = 3,  /* Diagnostic messages (Level 0: Base Level, ID letter D) */
	LTFS_DEBUG1 = 4,  /* Diagnostic messages (Level 1, ID letter C) */
	LTFS_DEBUG2 = 5,  /* Diagnostic messages (Level 2, ID letter B) */
	LTFS_DEBUG3 = 6,  /* Diagnostic messages (Level 3, ID letter A), the highest level */
};

extern int ltfs_log_level;
extern int ltfs_syslog_level;
extern bool ltfs_print_thread_id;

/**
 * Derive log level from the severity character at position 7 of a message ID string.
 * Message IDs follow the format A[CC][NNNN][S] where S is E/W/I for errors,
 * warnings and information, and D/C/B/A for debug levels 3/4/5/6.
 */
static inline int ltfsmsg_level(const char *id)
{
	char sev = id[7];
	switch (sev) {
		case 'E': return LTFS_ERR;
		case 'W': return LTFS_WARN;
		case 'I': return LTFS_INFO;
		case 'D': return LTFS_DEBUG;
		case 'C': return LTFS_DEBUG1;
		case 'B': return LTFS_DEBUG2;
		case 'A': return LTFS_DEBUG3;
		default:  return LTFS_ERR;
	}
}

/* Wrapper for ltfsmsg_internal. It only invokes the message print function if the requested
 * log level is not too verbose for stderr or for syslog; ltfsmsg_internal picks the outputs. */
#ifdef MSG_CHECK
#include "ltfsmsg.h"
#define ltfsmsg(id, ...)					\
	do {										\
		printf(id, ##__VA_ARGS__);		\
	} while(0)
#else
#define ltfsmsg(id, ...) \
	do { \
		if (ltfsmsg_level(#id) <= ltfs_log_level || ltfsmsg_level(#id) <= ltfs_syslog_level) \
			ltfsmsg_internal(true, ltfsmsg_level(#id), NULL, #id, ##__VA_ARGS__);	\
	} while (0)
#endif

/* CAUTION: ltfsmsg_buffer takes message ID as a text literal */
/* Wrapper for ltfsmsg_internal. It only invokes the message print function if the requested
 * log level is not too verbose for stderr or for syslog; ltfsmsg_internal picks the outputs. */
#define ltfsmsg_buffer(id, buffer, ...)	\
	do { \
		*buffer = NULL; \
		if (ltfsmsg_level(id) <= ltfs_log_level || ltfsmsg_level(id) <= ltfs_syslog_level) \
			ltfsmsg_internal(true, ltfsmsg_level(id), buffer, id, ##__VA_ARGS__);	\
	} while (0)

/* Wrapper for ltfsmsg_internal that prints a message without the LTFSnnnnn prefix. It
 * always invokes the message print function, regardless of the message level. */
#ifdef MSG_CHECK
#define ltfsresult(id, ...)						\
	do {										\
		printf(id, ##__VA_ARGS__);		\
	} while(0)
#else
#define ltfsresult(id, ...)						\
	do {																\
		ltfsmsg_internal(false, LTFS_DEBUG3 + 1, NULL, #id, ##__VA_ARGS__); \
	} while (0)
#endif

/* Shortcut for asserting that a function argument is not NULL. It generates an error-level
 * message if the given argument is NULL. Functions for which a NULL argument is a warning
 * should not use this macro. */
#define CHECK_ARG_NULL(var, ret) \
	do { \
		if (! (var)) { \
			ltfsmsg(ALC0006E, #var, __FUNCTION__); \
			return ret; \
		} \
	} while (0)

/**
 * Initialize the logging and error reporting functions.
 * @param log_level Logging level (generally one of LTFS_ERR...LTFS_DEBUG3).
 * @param use_syslog Send error/warning/info messages to syslog? This function does not call
 *                   openlog(); the calling application may do so if it wants to.
 * @param print_thread_id Print thread ID to the message.
 * @return 0 on success or a negative value on error.
 */
int ltfsprintf_init(int log_level, bool use_syslog, bool print_thread_id);

/**
 * Tear down the logging and error reporting framework.
 */
void ltfsprintf_finish();

/**
 * Update ltfs_log_level
 */
int ltfsprintf_set_log_level(int log_level);

/**
 * Load messages for a plugin from the specified resource name.
 * @param bundle_name Message bundle name.
 * @param bundle_data Message bundle data structure.
 * @param messages On success, contains a handle to the loaded message bundles. That handle
 *                 should be passed to @ltfsprintf_unload_plugin later.
 * @return 0 on success or a negative value on error.
 */
int ltfsprintf_load_plugin(const char *bundle_name, void *bundle_data, void **messages);

/**
 * Stop using messages from the given plugin message bundle.
 * @param handle Message bundle handle, as returned by @ltfsprintf_load_plugin.
 */
void ltfsprintf_unload_plugin(void *handle);

/**
 * Print a message in the system locale. Any extra arguments are substituted into the
 * format string. The current logging level is ignored, so the ltfsmsg macro
 * (which calls this function) should be used instead.
 * The generated output goes to stderr. If syslog is enabled, messages up to the syslog
 * level go to syslog as well.
 * @param print_id Print the message prefix LTFSnnnnn ?
 * @param level Log level of this message, must be one of the ltfs_log_levels (LTFS_ERROR, etc.).
 * @param id Unique ID of this error.
 * @return 0 if a message was printed or a negative value on error.
 */
int ltfsmsg_internal(bool print_id, int level, char **msg_out, const char *id, ...);

#ifdef __cplusplus
}
#endif

#endif /* __ltfslogging_h */
