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
** FILE NAME:       changer_drivers/linux/sg/sg_changer.c
**
** DESCRIPTION:     Medium changer plugin over the Linux sg driver. Builds the
**                  SMC commands with smc.c, sends them with SG_IO and switches
**                  to another path to the same changer when the current one
**                  is lost (every control path drive of an IBM library offers
**                  the changer as its LUN 1).
**
*************************************************************************************
*/

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <scsi/sg.h>

#include "libltfs/ltfs.h"
#include "libltfs/ltfs_error.h"
#include "libltfs/ltfslogging.h"
#include "libaltfschanger/changer_ops.h"
#include "changer_drivers/smc.h"
#include "changer_drivers/smc_sense.h"

#define SG_CHANGER_MAX_SENSE        (255)
#define SG_CHANGER_INQUIRY_LEN      (96)
#define SG_CHANGER_MODE_SENSE_LEN   (255)
#define SG_CHANGER_RES_FIRST_ALLOC  (65536)
#define SG_CHANGER_RES_MAX_ROUNDS   (16)
#define SG_CHANGER_UA_DRAIN_TRIES   (8)

/* Linux SCSI mid layer host and driver status values */
#define HOST_OK          (0x00)
#define HOST_NO_CONNECT  (0x01)
#define HOST_BUS_BUSY    (0x02)
#define HOST_TIME_OUT    (0x03)
#define HOST_BAD_TARGET  (0x04)
#define HOST_ABORT       (0x05)
#define HOST_RESET       (0x08)
#define HOST_SOFT_ERROR  (0x0b)
#define HOST_IMM_RETRY   (0x0c)
#define HOST_REQUEUE     (0x0d)
#define HOST_TRANS_DISR  (0x0e)
#define HOST_TRANS_FAIL  (0x0f)
#define HOST_TARGET_FAIL (0x10)
#define HOST_NEXUS_FAIL  (0x11)

#define DRIVER_OK        (0x00)
#define DRIVER_BUSY      (0x01)
#define DRIVER_TIMEOUT   (0x06)
#define DRIVER_SENSE     (0x08)
#define SUGGEST_RETRY    (0x10)
#define SUGGEST_SENSE    (0x80)

#define SCSI_GOOD                 (0x00)
#define SCSI_CHECK_CONDITION      (0x01)
#define SCSI_BUSY                 (0x04)
#define SCSI_RESERVATION_CONFLICT (0x0c)

struct sg_changer {
	int                 fd;
	char               *devname;	/**< path in use, "/dev/sgN" */
	struct changer_info info;
	bool                reconnecting;
};

/* Message bundle */
extern char changer_linux_sg_dat[];

const char *changer_get_message_bundle_name(void **message_data)
{
	*message_data = changer_linux_sg_dat;
	return "changer_linux_sg";
}

/* ---------------------------------------------------------------------- */
/* Issuing a command                                                      */
/* ---------------------------------------------------------------------- */

static int _reconnect(struct sg_changer *priv);

static int _issue_raw(int fd, struct smc_cdb *cmd, void *data, uint32_t *sense_value)
{
	sg_io_hdr_t req;
	unsigned char sense[SG_CHANGER_MAX_SENSE];
	int ret;
	int retries = 0;
	unsigned char masked_status;

	if (sense_value)
		*sense_value = 0;

retry:
	memset(&req, 0, sizeof(req));
	memset(sense, 0, sizeof(sense));
	req.interface_id = 'S';
	req.cmd_len      = cmd->cdb_len;
	req.cmdp         = cmd->cdb;
	req.mx_sb_len    = sizeof(sense);
	req.sbp          = sense;
	req.timeout      = cmd->timeout * 1000;
	req.dxfer_len    = cmd->data_len;
	req.dxferp       = data;
	switch (cmd->direction) {
		case SMC_DIR_IN:  req.dxfer_direction = SG_DXFER_FROM_DEV; break;
		case SMC_DIR_OUT: req.dxfer_direction = SG_DXFER_TO_DEV;   break;
		default:          req.dxfer_direction = SG_DXFER_NONE;     break;
	}

	ret = ioctl(fd, SG_IO, &req);
	if (ret < 0) {
		if (errno == ENODEV || errno == ENXIO)
			return -EDEV_CONNECTION_LOST;
		if (errno == ENOMEM)
			return -EDEV_BUFFER_ALLOCATE_ERROR;
		return -EDEV_INTERNAL_ERROR;
	}

	if (req.host_status) {
		switch (req.host_status) {
			case HOST_NO_CONNECT:
			case HOST_BAD_TARGET:
			case HOST_RESET:
			case HOST_TRANS_DISR:
			case HOST_TRANS_FAIL:
			case HOST_TARGET_FAIL:
				return -EDEV_CONNECTION_LOST;
			case HOST_BUS_BUSY:
				return -EDEV_DEVICE_BUSY;
			case HOST_TIME_OUT:
				return -EDEV_TIMEOUT;
			case HOST_ABORT:
				return -EDEV_ABORTED_COMMAND;
			case HOST_NEXUS_FAIL:
				return -EDEV_RESERVATION_CONFLICT;
			case HOST_SOFT_ERROR:
			case HOST_IMM_RETRY:
			case HOST_REQUEUE:
				if (retries++ < 1)
					goto retry;
				return -EDEV_HOST_ERROR;
			default:
				ltfsmsg(ACG0010I, req.host_status, req.driver_status);
				return -EDEV_HOST_ERROR;
		}
	}

	masked_status = req.masked_status;
	if (req.driver_status) {
		switch (req.driver_status & 0x0F) {
			case DRIVER_OK:
				break;
			case DRIVER_BUSY:
				return -EDEV_DEVICE_BUSY;
			case DRIVER_TIMEOUT:
				return -EDEV_TIMEOUT;
			case DRIVER_SENSE:
				masked_status = SCSI_CHECK_CONDITION;
				break;
			default:
				ltfsmsg(ACG0010I, req.host_status, req.driver_status);
				return -EDEV_DRIVER_ERROR;
		}
		if ((req.driver_status & 0xF0) == SUGGEST_RETRY) {
			if (retries++ < 1)
				goto retry;
			return -EDEV_DRIVER_ERROR;
		}
		if ((req.driver_status & 0xF0) == SUGGEST_SENSE)
			masked_status = SCSI_CHECK_CONDITION;
	}

	switch (masked_status) {
		case SCSI_GOOD:
			return DEVICE_GOOD;
		case SCSI_CHECK_CONDITION:
			if (req.sb_len_wr) {
				const char *msg = NULL;
				uint32_t s = smc_sense_value(sense, req.sb_len_wr);
				if (sense_value)
					*sense_value = s;
				ret = smc_sense_to_errorcode(s, &msg);
				ltfsmsg(ACG0005I, s, cmd->desc, msg ? msg : "-");
				return ret;
			}
			return -EDEV_NO_SENSE;
		case SCSI_BUSY:
			return -EDEV_DEVICE_BUSY;
		case SCSI_RESERVATION_CONFLICT:
			return -EDEV_RESERVATION_CONFLICT;
		default:
			ltfsmsg(ACG0014E, masked_status);
			return -EDEV_TARGET_ERROR;
	}
}

/**
 * Issue a command on the open changer. A lost connection triggers one
 * attempt to reach the changer through another path; when that works the
 * caller gets -EDEV_NEED_FAILOVER and decides whether to repeat the command.
 */
static int _issue(struct sg_changer *priv, struct smc_cdb *cmd, void *data, uint32_t *sense_value)
{
	int ret;

	if (priv->fd < 0)
		return -EDEV_NO_CONNECTION;

	ret = _issue_raw(priv->fd, cmd, data, sense_value);
	if (ret != DEVICE_GOOD)
		ltfsmsg(ACG0004D, cmd->desc, cmd->cdb[0], ret);

	if (ret == -EDEV_CONNECTION_LOST && !priv->reconnecting) {
		int ret_fo;
		priv->reconnecting = true;
		ret_fo = _reconnect(priv);
		priv->reconnecting = false;
		if (ret_fo == 0)
			return -EDEV_NEED_FAILOVER;
		return -EDEV_NO_CONNECTION;
	}

	return ret;
}

/* ---------------------------------------------------------------------- */
/* Identification and enumeration                                         */
/* ---------------------------------------------------------------------- */

static int _identify(int fd, uint8_t *peripheral_type, char *vendor, size_t vendor_size,
					 char *product, size_t product_size, char *rev, size_t rev_size,
					 char *serial, size_t serial_size)
{
	struct smc_cdb cmd;
	uint8_t buf[SG_CHANGER_INQUIRY_LEN];
	int ret;

	smc_build_inquiry(&cmd, 0, sizeof(buf));
	ret = _issue_raw(fd, &cmd, buf, NULL);
	if (ret < 0)
		return ret;
	ret = smc_parse_inquiry(buf, sizeof(buf), peripheral_type, vendor, vendor_size,
							product, product_size, rev, rev_size);
	if (ret < 0)
		return ret;

	if (serial) {
		smc_build_inquiry(&cmd, 0x80, sizeof(buf));
		ret = _issue_raw(fd, &cmd, buf, NULL);
		if (ret < 0)
			return ret;
		ret = smc_parse_unit_serial(buf, sizeof(buf), serial, serial_size);
		if (ret < 0)
			return ret;
	}

	return 0;
}

static int _open_node(const char *path, bool exclusive)
{
	int fd, flags;

	fd = open(path, O_RDWR | O_NONBLOCK | (exclusive ? O_EXCL : 0));
	if (fd < 0) {
		fd = open(path, O_RDONLY | O_NONBLOCK | (exclusive ? O_EXCL : 0));
		if (fd < 0)
			return -1;
	}

	/* The device back to blocking mode: O_NONBLOCK only avoids a hang in open() */
	flags = fcntl(fd, F_GETFL, 0);
	if (flags >= 0)
		fcntl(fd, F_SETFL, flags & ~O_NONBLOCK);

	return fd;
}

/**
 * Walk /dev/sg* and report every medium changer. With serial_filter only the
 * paths to that changer are reported. buf may be NULL to count.
 */
static int _scan(struct tc_drive_info *buf, int count, const char *serial_filter)
{
	DIR *dp;
	struct dirent *entry;
	int found = 0;
	char path[PATH_MAX];
	char vendor[TAPE_VENDOR_NAME_LEN_MAX + 1], product[TAPE_MODEL_NAME_LEN_MAX + 1];
	char rev[PRODUCT_REV_LENGTH + 1], serial[TAPE_SERIAL_LEN_MAX + 1];
	uint8_t ptype;
	struct sg_scsi_id scsi_id;

	dp = opendir("/dev");
	if (!dp) {
		ltfsmsg(ACG0011I, errno);
		return -EDEV_DEVICE_UNOPENABLE;
	}

	while ((entry = readdir(dp)) != NULL) {
		int fd;

		if (strncmp(entry->d_name, "sg", 2) || !entry->d_name[2])
			continue;
		snprintf(path, sizeof(path), "/dev/%s", entry->d_name);

		fd = _open_node(path, false);
		if (fd < 0)
			continue;

		if (_identify(fd, &ptype, vendor, sizeof(vendor), product, sizeof(product),
					  rev, sizeof(rev), serial, sizeof(serial)) < 0) {
			close(fd);
			continue;
		}
		if (ptype != SMC_PERIPHERAL_MEDIUM_CHANGER) {
			ltfsmsg(ACG0015D, path, ptype);
			close(fd);
			continue;
		}
		if (serial_filter && strcmp(serial, serial_filter)) {
			close(fd);
			continue;
		}

		if (buf && found < count) {
			memset(&buf[found], 0, sizeof(buf[found]));
			strncpy(buf[found].name,          path,    TAPE_DEVNAME_LEN_MAX);
			strncpy(buf[found].vendor,        vendor,  TAPE_VENDOR_NAME_LEN_MAX);
			strncpy(buf[found].model,         product, TAPE_MODEL_NAME_LEN_MAX);
			strncpy(buf[found].serial_number, serial,  TAPE_SERIAL_LEN_MAX);
			strncpy(buf[found].product_rev,   rev,     PRODUCT_REV_LENGTH);
			snprintf(buf[found].product_name, PRODUCT_NAME_LENGTH + 1, " [%s]", product);
			buf[found].lun = -1;
			if (!ioctl(fd, SG_GET_SCSI_ID, &scsi_id)) {
				buf[found].host    = scsi_id.host_no;
				buf[found].channel = scsi_id.channel;
				buf[found].target  = scsi_id.scsi_id;
				buf[found].lun     = scsi_id.lun;
			}
		}
		found++;
		close(fd);
	}

	closedir(dp);
	return found;
}

/* Compare two paths by their sg number so the order is stable */
static int _path_cmp(const void *a, const void *b)
{
	const struct tc_drive_info *x = a, *y = b;
	int nx = atoi(x->name + strlen("/dev/sg"));
	int ny = atoi(y->name + strlen("/dev/sg"));
	return nx - ny;
}

/* ---------------------------------------------------------------------- */
/* Opening                                                                */
/* ---------------------------------------------------------------------- */

static int _mode_sense(struct sg_changer *priv, uint8_t page, uint8_t *buf, size_t len)
{
	struct smc_cdb cmd;

	smc_build_mode_sense6(&cmd, page, len);
	return _issue(priv, &cmd, buf, NULL);
}

static int _read_info(struct sg_changer *priv)
{
	uint8_t buf[SG_CHANGER_MODE_SENSE_LEN];
	int ret;
	bool exchange = false;

	ret = _mode_sense(priv, SMC_MODE_PAGE_ELEMENT_ADDRESS, buf, sizeof(buf));
	if (ret < 0)
		return ret;
	ret = smc_parse_element_address_assignment(buf, sizeof(buf), &priv->info);
	if (ret < 0)
		return ret;

	/* The device capabilities page is optional: without it exchange stays enabled and the first failure disables it */
	priv->info.exchange = true;
	ret = _mode_sense(priv, SMC_MODE_PAGE_DEVICE_CAPABILITIES, buf, sizeof(buf));
	if (ret == 0 && smc_parse_device_capabilities(buf, sizeof(buf), &exchange) == 0)
		priv->info.exchange = exchange;

	return 0;
}

static bool _is_illegal_request(int ret)
{
	return (ret <= -EDEV_ILLEGAL_REQUEST && ret >= -(EDEV_ILLEGAL_REQUEST + 99))
		|| ret == -EDEV_UNSUPPORETD_COMMAND;
}

/**
 * Find out whether READ ELEMENT STATUS accepts VOLTAG and DVCID by trying
 * them on one element. A device that is not ready cannot be asked; the probe
 * is repeated at the next get_elements().
 */
static int _probe(struct sg_changer *priv)
{
	struct smc_cdb cmd;
	uint8_t buf[256];
	int ret;

	smc_build_test_unit_ready(&cmd);
	ret = _issue(priv, &cmd, NULL, NULL);
	if (ret < 0)
		return ret;

	priv->info.barcode_reader = true;
	if (priv->info.storage_count) {
		smc_build_read_element_status(&cmd, CHANGER_ELEMENT_STORAGE, priv->info.storage_start, 1,
									  true, false, true, sizeof(buf));
		ret = _issue(priv, &cmd, buf, NULL);
		if (_is_illegal_request(ret))
			priv->info.barcode_reader = false;
		else if (ret < 0)
			return ret;
	}

	priv->info.drive_id = true;
	if (priv->info.dt_count) {
		smc_build_read_element_status(&cmd, CHANGER_ELEMENT_DATA_TRANSFER, priv->info.dt_start, 1,
									  false, true, true, sizeof(buf));
		ret = _issue(priv, &cmd, buf, NULL);
		if (_is_illegal_request(ret))
			priv->info.drive_id = false;
		else if (ret < 0)
			return ret;
	}

	priv->info.probed = true;
	return 0;
}

static int _open_path(struct sg_changer *priv, const char *path)
{
	uint8_t ptype;
	int ret;

	priv->fd = _open_node(path, true);
	if (priv->fd < 0) {
		ltfsmsg(ACG0002E, path, errno);
		return -EDEV_DEVICE_UNOPENABLE;
	}

	ret = _identify(priv->fd, &ptype, priv->info.vendor, sizeof(priv->info.vendor),
					priv->info.model, sizeof(priv->info.model),
					priv->info.product_rev, sizeof(priv->info.product_rev),
					priv->info.serial_number, sizeof(priv->info.serial_number));
	if (ret < 0) {
		close(priv->fd);
		priv->fd = -1;
		return ret;
	}
	if (ptype != SMC_PERIPHERAL_MEDIUM_CHANGER) {
		ltfsmsg(ACG0015D, path, ptype);
		close(priv->fd);
		priv->fd = -1;
		return -EDEV_DEVICE_UNSUPPORTABLE;
	}

	free(priv->devname);
	priv->devname = strdup(path);
	if (!priv->devname) {
		close(priv->fd);
		priv->fd = -1;
		return -EDEV_NO_MEMORY;
	}

	return 0;
}

/**
 * Open the changer through any path with the given serial. Paths are tried
 * in sg number order; one that is held exclusively by another process is
 * skipped.
 */
static int _open_by_serial(struct sg_changer *priv, const char *serial)
{
	struct tc_drive_info *paths;
	int n, i, ret = -EDEV_DEVICE_UNOPENABLE;

	n = _scan(NULL, 0, serial);
	if (n <= 0) {
		ltfsmsg(ACG0006I, serial);
		return -EDEV_DEVICE_UNOPENABLE;
	}
	paths = calloc(n, sizeof(*paths));
	if (!paths)
		return -EDEV_NO_MEMORY;
	n = _scan(paths, n, serial);
	if (n <= 0) {
		free(paths);
		ltfsmsg(ACG0006I, serial);
		return -EDEV_DEVICE_UNOPENABLE;
	}
	qsort(paths, n, sizeof(*paths), _path_cmp);

	for (i = 0; i < n; i++) {
		if (priv->devname && !strcmp(priv->devname, paths[i].name))
			continue;	/* the path that was just lost: other paths first */
		ret = _open_path(priv, paths[i].name);
		if (ret == 0)
			break;
	}
	if (ret < 0 && priv->devname) {
		/* No other path works: the lost one may be back (reset, re-plug) */
		for (i = 0; i < n; i++) {
			if (!strcmp(priv->devname, paths[i].name)) {
				ret = _open_path(priv, paths[i].name);
				break;
			}
		}
	}

	free(paths);
	return ret;
}

/* Swallow the unit attentions a new I_T nexus carries (power on, reset, ...) */
static void _drain_unit_attention(struct sg_changer *priv)
{
	struct smc_cdb cmd;
	int i, ret;

	for (i = 0; i < SG_CHANGER_UA_DRAIN_TRIES; i++) {
		smc_build_test_unit_ready(&cmd);
		ret = _issue_raw(priv->fd, &cmd, NULL, NULL);
		if (ret == DEVICE_GOOD || !IS_UNIT_ATTENTION(-ret))
			break;
	}
}

static int _reconnect(struct sg_changer *priv)
{
	char serial[TAPE_SERIAL_LEN_MAX + 1];
	char *lost;
	int ret;

	strncpy(serial, priv->info.serial_number, sizeof(serial));
	serial[sizeof(serial) - 1] = '\0';
	lost = priv->devname ? strdup(priv->devname) : NULL;

	ltfsmsg(ACG0007I, lost ? lost : "-", serial);

	if (priv->fd >= 0)
		close(priv->fd);
	priv->fd = -1;

	ret = _open_by_serial(priv, serial);
	if (ret < 0) {
		ltfsmsg(ACG0009E, serial);
		free(lost);
		return ret;
	}

	_drain_unit_attention(priv);
	ltfsmsg(ACG0008I, serial, priv->devname);
	free(lost);
	return 0;
}

/* ---------------------------------------------------------------------- */
/* struct changer_ops                                                     */
/* ---------------------------------------------------------------------- */

int sg_changer_open(const char *devname, void **handle)
{
	struct sg_changer *priv;
	int ret;

	CHECK_ARG_NULL(devname, -LTFS_NULL_ARG);
	CHECK_ARG_NULL(handle, -LTFS_NULL_ARG);
	*handle = NULL;

	ltfsmsg(ACG0001I, devname);

	priv = calloc(1, sizeof(*priv));
	if (!priv)
		return -EDEV_NO_MEMORY;
	priv->fd = -1;

	if (devname[0] == '/')
		ret = _open_path(priv, devname);
	else
		ret = _open_by_serial(priv, devname);
	if (ret < 0) {
		free(priv->devname);
		free(priv);
		return ret;
	}

	_drain_unit_attention(priv);

	ret = _read_info(priv);
	if (ret < 0) {
		close(priv->fd);
		free(priv->devname);
		free(priv);
		return ret;
	}

	/* Optimistic until the device is ready to be asked */
	priv->info.barcode_reader = true;
	priv->info.drive_id = true;
	priv->info.probed = false;
	(void)_probe(priv);

	ltfsmsg(ACG0003I, priv->devname, priv->info.vendor, priv->info.model, priv->info.serial_number,
			priv->info.transport_count, priv->info.storage_count, priv->info.ie_count, priv->info.dt_count);

	*handle = priv;
	return 0;
}

int sg_changer_close(void *handle)
{
	struct sg_changer *priv = handle;

	CHECK_ARG_NULL(handle, -LTFS_NULL_ARG);

	if (priv->fd >= 0)
		close(priv->fd);
	free(priv->devname);
	free(priv);
	return 0;
}

/* A forked process gives the descriptor up: nothing is sent to the changer */
void sg_changer_close_raw(void *handle)
{
	struct sg_changer *priv = handle;

	if (priv && priv->fd >= 0) {
		close(priv->fd);
		priv->fd = -1;
	}
}

int sg_changer_is_connected(const char *devname)
{
	int fd, ret;
	uint8_t ptype;

	CHECK_ARG_NULL(devname, -LTFS_NULL_ARG);

	if (devname[0] != '/')
		return _scan(NULL, 0, devname) > 0 ? 0 : -EDEV_DEVICE_UNOPENABLE;

	fd = _open_node(devname, false);
	if (fd < 0)
		return -EDEV_DEVICE_UNOPENABLE;
	ret = _identify(fd, &ptype, NULL, 0, NULL, 0, NULL, 0, NULL, 0);
	close(fd);
	if (ret < 0)
		return ret;
	return ptype == SMC_PERIPHERAL_MEDIUM_CHANGER ? 0 : -EDEV_DEVICE_UNSUPPORTABLE;
}

int sg_changer_test_unit_ready(void *handle)
{
	struct sg_changer *priv = handle;
	struct smc_cdb cmd;

	CHECK_ARG_NULL(handle, -LTFS_NULL_ARG);

	smc_build_test_unit_ready(&cmd);
	return _issue(priv, &cmd, NULL, NULL);
}

int sg_changer_inquiry(void *handle, struct tc_inq *inq)
{
	struct sg_changer *priv = handle;
	struct smc_cdb cmd;
	uint8_t buf[SG_CHANGER_INQUIRY_LEN];
	int ret;

	CHECK_ARG_NULL(handle, -LTFS_NULL_ARG);
	CHECK_ARG_NULL(inq, -LTFS_NULL_ARG);

	memset(inq, 0, sizeof(*inq));
	smc_build_inquiry(&cmd, 0, sizeof(buf));
	ret = _issue(priv, &cmd, buf, NULL);
	if (ret < 0)
		return ret;

	inq->devicetype = buf[0] & 0x1F;
	inq->cmdque     = (buf[7] & 0x02) != 0;
	memcpy(inq->vid, buf + 8, 8);
	memcpy(inq->pid, buf + 16, 16);
	memcpy(inq->revision, buf + 32, 4);
	memcpy(inq->vendor, buf + 36, 20);
	return 0;
}

int sg_changer_get_serialnumber(void *handle, char **result)
{
	struct sg_changer *priv = handle;

	CHECK_ARG_NULL(handle, -LTFS_NULL_ARG);
	CHECK_ARG_NULL(result, -LTFS_NULL_ARG);

	*result = strdup(priv->info.serial_number);
	return *result ? 0 : -EDEV_NO_MEMORY;
}

int sg_changer_get_info(void *handle, struct changer_info *info)
{
	struct sg_changer *priv = handle;

	CHECK_ARG_NULL(handle, -LTFS_NULL_ARG);
	CHECK_ARG_NULL(info, -LTFS_NULL_ARG);

	*info = priv->info;
	return 0;
}

int sg_changer_get_device_list(struct tc_drive_info *buf, int count)
{
	return _scan(buf, count, NULL);
}

static void _type_range(const struct changer_info *info, enum changer_element_type type,
						uint16_t *start, uint16_t *count)
{
	switch (type) {
		case CHANGER_ELEMENT_TRANSPORT:
			*start = info->transport_start; *count = info->transport_count; break;
		case CHANGER_ELEMENT_STORAGE:
			*start = info->storage_start;   *count = info->storage_count;   break;
		case CHANGER_ELEMENT_IMPORT_EXPORT:
			*start = info->ie_start;        *count = info->ie_count;        break;
		case CHANGER_ELEMENT_DATA_TRANSFER:
			*start = info->dt_start;        *count = info->dt_count;        break;
		default: {
			/* every type: from the lowest address to the highest */
			uint32_t lo = 0xFFFF, hi = 0;
			const uint16_t s[4] = { info->transport_start, info->storage_start, info->ie_start, info->dt_start };
			const uint16_t c[4] = { info->transport_count, info->storage_count, info->ie_count, info->dt_count };
			int i;
			for (i = 0; i < 4; i++) {
				if (!c[i])
					continue;
				if (s[i] < lo)
					lo = s[i];
				if ((uint32_t)s[i] + c[i] - 1 > hi)
					hi = (uint32_t)s[i] + c[i] - 1;
			}
			if (hi < lo) {
				*start = 0; *count = 0;
			} else {
				*start = (uint16_t)lo; *count = (uint16_t)(hi - lo + 1);
			}
			break;
		}
	}
}

int sg_changer_get_elements(void *handle, enum changer_element_type type, uint16_t start,
							uint16_t count, struct changer_element **elements, size_t *n)
{
	struct sg_changer *priv = handle;
	struct smc_cdb cmd;
	uint8_t *buf = NULL;
	size_t alloc = SG_CHANGER_RES_FIRST_ALLOC;
	uint16_t range_start, range_count, want_start, want_count;
	uint32_t want_end;
	int ret = 0, rounds = 0;

	CHECK_ARG_NULL(handle, -LTFS_NULL_ARG);
	CHECK_ARG_NULL(elements, -LTFS_NULL_ARG);
	CHECK_ARG_NULL(n, -LTFS_NULL_ARG);

	*elements = NULL;
	*n = 0;

	if (!priv->info.probed)
		(void)_probe(priv);

	_type_range(&priv->info, type, &range_start, &range_count);
	want_start = start;
	want_count = count;
	if (count == 0) {
		want_start = range_start;
		want_count = range_count;
	}
	if (want_count == 0)
		return 0;
	want_end = (uint32_t)want_start + want_count;	/* exclusive */

	buf = malloc(alloc);
	if (!buf)
		return -EDEV_NO_MEMORY;

	while (want_start < want_end && rounds++ < SG_CHANGER_RES_MAX_ROUNDS) {
		uint16_t first = 0, available = 0;
		uint32_t report_bytes = 0;
		size_t before = *n;
		uint16_t this_count = (uint16_t)(want_end - want_start);

		smc_build_read_element_status(&cmd, (uint8_t)type, want_start, this_count,
									  priv->info.barcode_reader, priv->info.drive_id, true,
									  (uint32_t)alloc);
		ret = _issue(priv, &cmd, buf, NULL);
		if (ret < 0)
			break;

		ret = smc_parse_element_status(buf, alloc, elements, n, &first, &available, &report_bytes);
		if (ret < 0)
			break;

		if (*n == before) {
			/* Nothing fit, or nothing exists: grow once for a report that did not fit, else stop */
			if (report_bytes + 8 > alloc && alloc < SMC_MAX_ALLOCATION_LENGTH) {
				uint8_t *grown;
				size_t need = report_bytes + 8;
				if (need > SMC_MAX_ALLOCATION_LENGTH)
					need = SMC_MAX_ALLOCATION_LENGTH;
				grown = realloc(buf, need);
				if (!grown) {
					ret = -EDEV_NO_MEMORY;
					break;
				}
				buf = grown;
				alloc = need;
				continue;
			}
			break;
		}

		if (*n - before >= available)
			break;	/* the device had no more elements for this request */

		/* More descriptors exist than fit: continue after the last one received */
		want_start = (uint16_t)((*elements)[*n - 1].address + 1);
	}

	free(buf);
	if (ret < 0) {
		free(*elements);
		*elements = NULL;
		*n = 0;
	}
	return ret;
}

int sg_changer_move(void *handle, uint16_t transport, uint16_t source, uint16_t dest)
{
	struct sg_changer *priv = handle;
	struct smc_cdb cmd;

	CHECK_ARG_NULL(handle, -LTFS_NULL_ARG);

	smc_build_move_medium(&cmd, transport, source, dest);
	return _issue(priv, &cmd, NULL, NULL);
}

int sg_changer_exchange(void *handle, uint16_t transport, uint16_t source, uint16_t dest1, uint16_t dest2)
{
	struct sg_changer *priv = handle;
	struct smc_cdb cmd;
	int ret;

	CHECK_ARG_NULL(handle, -LTFS_NULL_ARG);

	if (!priv->info.exchange)
		return -EDEV_UNSUPPORTED_FUNCTION;

	smc_build_exchange_medium(&cmd, transport, source, dest1, dest2);
	ret = _issue(priv, &cmd, NULL, NULL);
	if (ret == -EDEV_UNSUPPORETD_COMMAND) {
		ltfsmsg(ACG0012I, priv->devname, "EXCHANGE MEDIUM", "two MOVE MEDIUM commands");
		priv->info.exchange = false;
		return -EDEV_UNSUPPORTED_FUNCTION;
	}
	return ret;
}

int sg_changer_prevent_medium_removal(void *handle)
{
	struct sg_changer *priv = handle;
	struct smc_cdb cmd;
	int ret;

	CHECK_ARG_NULL(handle, -LTFS_NULL_ARG);

	smc_build_prevent_allow(&cmd, true);
	ret = _issue(priv, &cmd, NULL, NULL);
	if (ret == -EDEV_UNSUPPORETD_COMMAND)
		return -EDEV_UNSUPPORTED_FUNCTION;
	return ret;
}

int sg_changer_allow_medium_removal(void *handle)
{
	struct sg_changer *priv = handle;
	struct smc_cdb cmd;
	int ret;

	CHECK_ARG_NULL(handle, -LTFS_NULL_ARG);

	smc_build_prevent_allow(&cmd, false);
	ret = _issue(priv, &cmd, NULL, NULL);
	if (ret == -EDEV_UNSUPPORETD_COMMAND)
		return -EDEV_UNSUPPORTED_FUNCTION;
	return ret;
}

int sg_changer_scan(void *handle, uint16_t start, uint16_t count)
{
	struct sg_changer *priv = handle;
	struct smc_cdb cmd;
	int ret;

	CHECK_ARG_NULL(handle, -LTFS_NULL_ARG);

	if (count) {
		smc_build_initialize_element_status_range(&cmd, start, count);
		ret = _issue(priv, &cmd, NULL, NULL);
		if (!_is_illegal_request(ret))
			return ret;
		ltfsmsg(ACG0012I, priv->devname, "INITIALIZE ELEMENT STATUS WITH RANGE", "INITIALIZE ELEMENT STATUS");
	}

	smc_build_initialize_element_status(&cmd);
	return _issue(priv, &cmd, NULL, NULL);
}

void sg_changer_help_message(const char *progname)
{
	(void)progname;
	ltfsresult(ACG0013I);
}

int sg_changer_parse_opts(void *handle, void *opt_args)
{
	(void)handle;
	(void)opt_args;
	return 0;
}

struct changer_ops sg_changer_handler = {
	.open                   = sg_changer_open,
	.close                  = sg_changer_close,
	.is_connected           = sg_changer_is_connected,
	.test_unit_ready        = sg_changer_test_unit_ready,
	.inquiry                = sg_changer_inquiry,
	.get_serialnumber       = sg_changer_get_serialnumber,
	.get_info               = sg_changer_get_info,
	.get_device_list        = sg_changer_get_device_list,
	.get_elements           = sg_changer_get_elements,
	.move                   = sg_changer_move,
	.exchange               = sg_changer_exchange,
	.prevent_medium_removal = sg_changer_prevent_medium_removal,
	.allow_medium_removal   = sg_changer_allow_medium_removal,
	.scan                   = sg_changer_scan,
	.help_message           = sg_changer_help_message,
	.parse_opts             = sg_changer_parse_opts,
	.close_raw              = sg_changer_close_raw,
};

struct changer_ops *changer_get_ops(void)
{
	return &sg_changer_handler;
}

LTFS_DEFINE_PLUGIN_ABI(changer_get_plugin_abi, LTFS_PLUGIN_TYPE_CHANGER, struct changer_ops)
