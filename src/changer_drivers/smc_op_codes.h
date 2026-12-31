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
** FILE NAME:       changer_drivers/smc_op_codes.h
**
** DESCRIPTION:     Operation codes of the SCSI Media Changer commands (SMC-3)
**                  and the vendor unique ones the plugins use.
**
*************************************************************************************
*/

#ifndef __smc_op_codes_h
#define __smc_op_codes_h

#ifdef __cplusplus
extern "C" {
#endif

enum smc_codes {
	SMC_EXCHANGE_MEDIUM                  = 0xA6,
	SMC_INITIALIZE_ELEMENT_STATUS        = 0x07,
	SMC_INITIALIZE_ELEMENT_STATUS_RANGE  = 0xE7,	/**< IBM vendor unique: INITIALIZE ELEMENT STATUS WITH RANGE */
	SMC_MOVE_MEDIUM                      = 0xA5,
	SMC_POSITION_TO_ELEMENT              = 0x2B,
	SMC_PREVENT_ALLOW_MEDIUM_REMOVAL     = 0x1E,
	SMC_READ_ELEMENT_STATUS              = 0xB8,
	SMC_REQUEST_VOLUME_ELEMENT_ADDRESS   = 0xB5,
	SMC_SEND_VOLUME_TAG                  = 0xB6,
};

#ifdef __cplusplus
}
#endif

#endif /* __smc_op_codes_h */
