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
** FILE NAME:       changer_drivers/smc.c
**
** DESCRIPTION:     SMC command descriptor blocks and the interpretation of the
**                  data they return (SMC-3, with the IBM vendor command for a
**                  ranged INITIALIZE ELEMENT STATUS).
**
*************************************************************************************
*/

#include "smc.h"

#include <stdlib.h>
#include <string.h>

#include "smc_op_codes.h"
#include "libltfs/ltfs_error.h"

/* Big endian field helpers that do not care about alignment */
static inline uint16_t be16(const uint8_t *p)
{
	return (uint16_t)((p[0] << 8) | p[1]);
}

static inline uint32_t be24(const uint8_t *p)
{
	return ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2];
}

static inline void put_be16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v >> 8);
	p[1] = (uint8_t)v;
}

static inline void put_be24(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v >> 16);
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)v;
}

/* Copy a space padded SCSI string and drop the padding (blanks and NULs) */
static void copy_trimmed(char *dst, size_t dst_size, const uint8_t *src, size_t src_len)
{
	size_t n = src_len;

	if (dst_size == 0)
		return;
	if (n > dst_size - 1)
		n = dst_size - 1;
	memcpy(dst, src, n);
	dst[n] = '\0';
	while (n > 0 && (dst[n - 1] == ' ' || dst[n - 1] == '\0'))
		dst[--n] = '\0';
}

static void init_cmd(struct smc_cdb *cmd, size_t cdb_len, enum smc_direction dir,
					 size_t data_len, int timeout, const char *desc)
{
	memset(cmd, 0, sizeof(*cmd));
	cmd->cdb_len   = cdb_len;
	cmd->direction = dir;
	cmd->data_len  = data_len;
	cmd->timeout   = timeout;
	cmd->desc      = desc;
}

void smc_build_test_unit_ready(struct smc_cdb *cmd)
{
	init_cmd(cmd, 6, SMC_DIR_NONE, 0, SMC_TIMEOUT_TEST_UNIT_READY, "TEST UNIT READY");
	cmd->cdb[0] = 0x00;
}

void smc_build_inquiry(struct smc_cdb *cmd, uint8_t vpd_page, size_t alloc)
{
	init_cmd(cmd, 6, SMC_DIR_IN, alloc, SMC_TIMEOUT_INQUIRY, "INQUIRY");
	cmd->cdb[0] = 0x12;
	if (vpd_page) {
		cmd->cdb[1] = 0x01;
		cmd->cdb[2] = vpd_page;
	}
	put_be16(cmd->cdb + 3, (uint16_t)alloc);
}

void smc_build_mode_sense6(struct smc_cdb *cmd, uint8_t page, size_t alloc)
{
	init_cmd(cmd, 6, SMC_DIR_IN, alloc, SMC_TIMEOUT_MODE_SENSE, "MODE SENSE");
	cmd->cdb[0] = 0x1A;
	cmd->cdb[1] = 0x08;	/* DBD: no block descriptors */
	cmd->cdb[2] = page & 0x3F;	/* PC = current values */
	cmd->cdb[4] = (uint8_t)alloc;
}

void smc_build_read_element_status(struct smc_cdb *cmd, uint8_t type, uint16_t start,
								   uint16_t count, bool voltag, bool dvcid, bool curdata,
								   uint32_t alloc)
{
	init_cmd(cmd, 12, SMC_DIR_IN, alloc, SMC_TIMEOUT_READ_ELEMENT_STATUS, "READ ELEMENT STATUS");
	cmd->cdb[0] = SMC_READ_ELEMENT_STATUS;
	cmd->cdb[1] = (uint8_t)((voltag ? 0x10 : 0x00) | (type & 0x0F));
	put_be16(cmd->cdb + 2, start);
	put_be16(cmd->cdb + 4, count);
	cmd->cdb[6] = (uint8_t)((curdata ? 0x02 : 0x00) | (dvcid ? 0x01 : 0x00));
	put_be24(cmd->cdb + 7, alloc);
}

void smc_build_move_medium(struct smc_cdb *cmd, uint16_t transport, uint16_t source, uint16_t dest)
{
	init_cmd(cmd, 12, SMC_DIR_NONE, 0, SMC_TIMEOUT_MOVE_MEDIUM, "MOVE MEDIUM");
	cmd->cdb[0] = SMC_MOVE_MEDIUM;
	put_be16(cmd->cdb + 2, transport);
	put_be16(cmd->cdb + 4, source);
	put_be16(cmd->cdb + 6, dest);
}

void smc_build_exchange_medium(struct smc_cdb *cmd, uint16_t transport, uint16_t source,
							   uint16_t dest1, uint16_t dest2)
{
	init_cmd(cmd, 12, SMC_DIR_NONE, 0, SMC_TIMEOUT_EXCHANGE_MEDIUM, "EXCHANGE MEDIUM");
	cmd->cdb[0] = SMC_EXCHANGE_MEDIUM;
	put_be16(cmd->cdb + 2, transport);
	put_be16(cmd->cdb + 4, source);
	put_be16(cmd->cdb + 6, dest1);
	put_be16(cmd->cdb + 8, dest2);
}

void smc_build_prevent_allow(struct smc_cdb *cmd, bool prevent)
{
	init_cmd(cmd, 6, SMC_DIR_NONE, 0, SMC_TIMEOUT_PREVENT_ALLOW, "PREVENT ALLOW MEDIUM REMOVAL");
	cmd->cdb[0] = SMC_PREVENT_ALLOW_MEDIUM_REMOVAL;
	cmd->cdb[4] = prevent ? 0x01 : 0x00;
}

void smc_build_initialize_element_status(struct smc_cdb *cmd)
{
	init_cmd(cmd, 6, SMC_DIR_NONE, 0, SMC_TIMEOUT_INITIALIZE_ELEMENTS, "INITIALIZE ELEMENT STATUS");
	cmd->cdb[0] = SMC_INITIALIZE_ELEMENT_STATUS;
}

void smc_build_initialize_element_status_range(struct smc_cdb *cmd, uint16_t start, uint16_t count)
{
	init_cmd(cmd, 10, SMC_DIR_NONE, 0, SMC_TIMEOUT_INITIALIZE_ELEMENTS, "INITIALIZE ELEMENT STATUS WITH RANGE");
	cmd->cdb[0] = SMC_INITIALIZE_ELEMENT_STATUS_RANGE;
	cmd->cdb[1] = 0x01;	/* RANGE */
	put_be16(cmd->cdb + 2, start);
	put_be16(cmd->cdb + 6, count);
}

int smc_parse_inquiry(const uint8_t *buf, size_t len, uint8_t *peripheral_type,
					  char *vendor, size_t vendor_size, char *product, size_t product_size,
					  char *rev, size_t rev_size)
{
	if (!buf || len < 36)
		return -EDEV_LENGTH_MISMATCH;

	if (peripheral_type)
		*peripheral_type = buf[0] & 0x1F;
	if (vendor)
		copy_trimmed(vendor, vendor_size, buf + 8, 8);
	if (product)
		copy_trimmed(product, product_size, buf + 16, 16);
	if (rev)
		copy_trimmed(rev, rev_size, buf + 32, 4);

	return 0;
}

int smc_parse_unit_serial(const uint8_t *buf, size_t len, char *serial, size_t serial_size)
{
	size_t page_len;

	if (!buf || len < 4 || !serial)
		return -EDEV_LENGTH_MISMATCH;
	if (buf[1] != 0x80)
		return -EDEV_INVALID_ARG;

	page_len = buf[3];
	if (page_len > len - 4)
		page_len = len - 4;
	copy_trimmed(serial, serial_size, buf + 4, page_len);

	return 0;
}

/* Locate a mode page in MODE SENSE(6) data */
static const uint8_t *find_mode_page(const uint8_t *buf, size_t len, uint8_t page, size_t *page_len)
{
	size_t data_len, bd_len, off;

	if (len < 4)
		return NULL;
	data_len = (size_t)buf[0] + 1;
	if (data_len > len)
		data_len = len;
	bd_len = buf[3];
	off = 4 + bd_len;

	while (off + 2 <= data_len) {
		uint8_t code = buf[off] & 0x3F;
		size_t plen = buf[off + 1];
		if (code == page) {
			if (off + 2 + plen > data_len)
				plen = data_len - off - 2;
			*page_len = plen;
			return buf + off;
		}
		off += 2 + plen;
	}

	return NULL;
}

int smc_parse_element_address_assignment(const uint8_t *buf, size_t len, struct changer_info *info)
{
	const uint8_t *page;
	size_t page_len = 0;

	if (!buf || !info)
		return -EDEV_INVALID_ARG;

	page = find_mode_page(buf, len, SMC_MODE_PAGE_ELEMENT_ADDRESS, &page_len);
	if (!page || page_len < 16)
		return -EDEV_LENGTH_MISMATCH;

	info->transport_start = be16(page + 2);
	info->transport_count = be16(page + 4);
	info->storage_start   = be16(page + 6);
	info->storage_count   = be16(page + 8);
	info->ie_start        = be16(page + 10);
	info->ie_count        = be16(page + 12);
	info->dt_start        = be16(page + 14);
	info->dt_count        = be16(page + 16);

	return 0;
}

int smc_parse_device_capabilities(const uint8_t *buf, size_t len, bool *exchange)
{
	const uint8_t *page;
	size_t page_len = 0;

	if (!buf || !exchange)
		return -EDEV_INVALID_ARG;

	page = find_mode_page(buf, len, SMC_MODE_PAGE_DEVICE_CAPABILITIES, &page_len);
	if (!page || page_len < 16)
		return -EDEV_LENGTH_MISMATCH;

	/* Bytes 12 to 15: exchange capability of MT, ST, I/E and DT sources */
	*exchange = ((page[12] | page[13] | page[14] | page[15]) & 0x0F) != 0;

	return 0;
}

/* Volume tag: 32 characters of identifier, 2 reserved, 2 of sequence number */
#define SMC_VOLTAG_FIELD_LEN (36)

static void parse_voltag(struct changer_element *e, const uint8_t *tag)
{
	copy_trimmed(e->voltag, sizeof(e->voltag), tag, CHANGER_VOLTAG_MAX);
	e->voltag_valid = (e->voltag[0] != '\0');
}

static void parse_dvcid(struct changer_element *e, const uint8_t *p, size_t avail)
{
	uint8_t code_set, id_type;
	size_t id_len;
	const uint8_t *id;

	if (avail < 4)
		return;
	code_set = p[0] & 0x0F;
	id_type  = p[1] & 0x0F;
	id_len   = p[3];
	id       = p + 4;
	if (id_len > avail - 4)
		id_len = avail - 4;
	if (id_len == 0 || code_set != 2)	/* only ASCII identifiers are useful here */
		return;

	/* A T10 vendor identification is "vendor (8) product (16) serial"; keep the serial */
	if (id_type == 1 && id_len > 24) {
		id += 24;
		id_len -= 24;
	}

	copy_trimmed(e->dvcid, sizeof(e->dvcid), id, id_len);
}

static void parse_descriptor(struct changer_element *e, enum changer_element_type type,
							 const uint8_t *d, size_t dlen, bool pvoltag, bool avoltag)
{
	size_t off;

	memset(e, 0, sizeof(*e));
	e->type       = type;
	e->address    = be16(d);
	e->full       = (d[2] & 0x01) != 0;
	e->exception  = (d[2] & 0x04) != 0;
	e->accessible = (d[2] & 0x08) != 0;
	if (type == CHANGER_ELEMENT_IMPORT_EXPORT) {
		e->impexp = (d[2] & 0x02) != 0;
		e->exenab = (d[2] & 0x10) != 0;
		e->inenab = (d[2] & 0x20) != 0;
	}
	if (dlen >= 6) {
		e->asc  = d[4];
		e->ascq = d[5];
	}
	if (dlen >= 12) {
		e->source_valid = (d[9] & 0x80) != 0;
		e->source       = be16(d + 10);
	}

	off = 12;
	if (pvoltag) {
		if (dlen >= off + SMC_VOLTAG_FIELD_LEN)
			parse_voltag(e, d + off);
		off += SMC_VOLTAG_FIELD_LEN;
	}
	if (avoltag)
		off += SMC_VOLTAG_FIELD_LEN;	/* alternate volume tag: not used */

	if (type == CHANGER_ELEMENT_DATA_TRANSFER && dlen > off)
		parse_dvcid(e, d + off, dlen - off);
}

int smc_parse_element_status(const uint8_t *buf, size_t len,
							 struct changer_element **elements, size_t *n,
							 uint16_t *first_address, uint16_t *elements_available,
							 uint32_t *report_bytes_available)
{
	size_t off, report_end;
	uint32_t report_len;

	if (!buf || !elements || !n)
		return -EDEV_INVALID_ARG;
	if (len < 8)
		return -EDEV_LENGTH_MISMATCH;

	report_len = be24(buf + 5);
	if (first_address)
		*first_address = be16(buf);
	if (elements_available)
		*elements_available = be16(buf + 2);
	if (report_bytes_available)
		*report_bytes_available = report_len;

	report_end = 8 + report_len;
	if (report_end > len)
		report_end = len;

	off = 8;
	while (off + 8 <= report_end) {
		enum changer_element_type type = (enum changer_element_type)buf[off];
		bool pvoltag = (buf[off + 1] & 0x80) != 0;
		bool avoltag = (buf[off + 1] & 0x40) != 0;
		size_t dlen  = be16(buf + off + 2);
		size_t page_data = be24(buf + off + 5);
		size_t page_end;

		off += 8;
		page_end = off + page_data;
		if (page_end > report_end)
			page_end = report_end;

		if (dlen < 12 || type < CHANGER_ELEMENT_TRANSPORT || type > CHANGER_ELEMENT_DATA_TRANSFER) {
			/* Not a layout this code understands: skip the page */
			off = page_end;
			continue;
		}

		while (off + dlen <= page_end) {
			struct changer_element *grown = realloc(*elements, (*n + 1) * sizeof(**elements));
			if (!grown)
				return -EDEV_NO_MEMORY;
			*elements = grown;
			parse_descriptor(&(*elements)[*n], type, buf + off, dlen, pvoltag, avoltag);
			(*n)++;
			off += dlen;
		}
		off = page_end;
	}

	return 0;
}

uint32_t smc_sense_value(const uint8_t *sense, size_t len)
{
	uint8_t sk = 0, asc = 0, ascq = 0;
	uint8_t format;

	if (!sense || len < 3)
		return 0;

	format = sense[0] & 0x7F;
	if (format == 0x72 || format == 0x73) {
		/* descriptor format */
		sk = sense[1] & 0x0F;
		if (len >= 4) {
			asc  = sense[2];
			ascq = sense[3];
		}
	} else {
		/* fixed format */
		sk = sense[2] & 0x0F;
		if (len >= 14) {
			asc  = sense[12];
			ascq = sense[13];
		}
	}

	return ((uint32_t)sk << 16) | ((uint32_t)asc << 8) | ascq;
}
