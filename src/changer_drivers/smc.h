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
** FILE NAME:       changer_drivers/smc.h
**
** DESCRIPTION:     SMC command descriptor blocks and the interpretation of the
**                  data they return. OS independent: the sg, cam and iokit
**                  plugins build the CDB here, send it their own way and hand
**                  the data back here. No I/O and no messages live in this file.
**
*************************************************************************************
*/

#ifndef __smc_h
#define __smc_h

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "libaltfschanger/changer_ops.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Data direction of a command */
enum smc_direction {
	SMC_DIR_NONE = 0,
	SMC_DIR_IN,		/**< device to host */
	SMC_DIR_OUT,	/**< host to device */
};

/** Timeouts in seconds. MOVE and EXCHANGE are minutes on a big library. */
#define SMC_TIMEOUT_TEST_UNIT_READY        (60)
#define SMC_TIMEOUT_INQUIRY                (10)
#define SMC_TIMEOUT_MODE_SENSE             (60)
#define SMC_TIMEOUT_READ_ELEMENT_STATUS    (300)
#define SMC_TIMEOUT_MOVE_MEDIUM            (600)
#define SMC_TIMEOUT_EXCHANGE_MEDIUM        (600)
#define SMC_TIMEOUT_PREVENT_ALLOW          (60)
#define SMC_TIMEOUT_INITIALIZE_ELEMENTS    (3600)

/** Mode pages of a medium changer */
#define SMC_MODE_PAGE_ELEMENT_ADDRESS      (0x1D)
#define SMC_MODE_PAGE_TRANSPORT_GEOMETRY   (0x1E)
#define SMC_MODE_PAGE_DEVICE_CAPABILITIES  (0x1F)

/** INQUIRY peripheral device type of a medium changer */
#define SMC_PERIPHERAL_MEDIUM_CHANGER      (0x08)

/** Largest allocation length READ ELEMENT STATUS can carry (24 bits) */
#define SMC_MAX_ALLOCATION_LENGTH          (0xFFFFFF)

/** A built command */
struct smc_cdb {
	uint8_t            cdb[16];
	size_t             cdb_len;
	enum smc_direction direction;
	size_t             data_len;	/**< bytes to transfer (allocation length for IN) */
	int                timeout;		/**< seconds */
	const char        *desc;		/**< command name for logs */
};

/* CDB builders */
void smc_build_test_unit_ready(struct smc_cdb *cmd);
void smc_build_inquiry(struct smc_cdb *cmd, uint8_t vpd_page, size_t alloc);
void smc_build_mode_sense6(struct smc_cdb *cmd, uint8_t page, size_t alloc);
void smc_build_read_element_status(struct smc_cdb *cmd, uint8_t type, uint16_t start,
								   uint16_t count, bool voltag, bool dvcid, bool curdata,
								   uint32_t alloc);
void smc_build_move_medium(struct smc_cdb *cmd, uint16_t transport, uint16_t source, uint16_t dest);
void smc_build_exchange_medium(struct smc_cdb *cmd, uint16_t transport, uint16_t source,
							   uint16_t dest1, uint16_t dest2);
void smc_build_prevent_allow(struct smc_cdb *cmd, bool prevent);
void smc_build_initialize_element_status(struct smc_cdb *cmd);
void smc_build_initialize_element_status_range(struct smc_cdb *cmd, uint16_t start, uint16_t count);

/* Interpretation of returned data */

/** Standard INQUIRY data: peripheral type, vendor, product, revision. */
int smc_parse_inquiry(const uint8_t *buf, size_t len, uint8_t *peripheral_type,
					  char *vendor, size_t vendor_size, char *product, size_t product_size,
					  char *rev, size_t rev_size);

/** Unit serial number VPD page (80h). */
int smc_parse_unit_serial(const uint8_t *buf, size_t len, char *serial, size_t serial_size);

/** MODE SENSE(6) data holding the element address assignment page (1Dh). */
int smc_parse_element_address_assignment(const uint8_t *buf, size_t len, struct changer_info *info);

/** MODE SENSE(6) data holding the device capabilities page (1Fh): does the device exchange? */
int smc_parse_device_capabilities(const uint8_t *buf, size_t len, bool *exchange);

/**
 * READ ELEMENT STATUS data. Appends the descriptors found to *elements
 * (reallocating it) and returns through the out parameters what the header
 * says: how many bytes of report the device has in total for the request
 * and how many elements match, so a caller can tell whether a second
 * command is needed.
 */
int smc_parse_element_status(const uint8_t *buf, size_t len,
							 struct changer_element **elements, size_t *n,
							 uint16_t *first_address, uint16_t *elements_available,
							 uint32_t *report_bytes_available);

/** Sense value (sense key << 16 | ASC << 8 | ASCQ) from fixed or descriptor format sense data. */
uint32_t smc_sense_value(const uint8_t *sense, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* __smc_h */
