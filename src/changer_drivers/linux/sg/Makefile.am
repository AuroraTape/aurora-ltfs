#
#
#  AA_Copyright_BEGIN
#
#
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
#  AA_Copyright_END
#

lib_LTLIBRARIES = libchanger-sg.la
BASENAMES = libchanger-sg

AM_LIBTOOLFLAGS = --tag=disable-static

libchanger_sg_la_SOURCES = sg_changer.c smc.c smc_sense.c
libchanger_sg_la_DEPENDENCIES = ../../../../messages/libchanger_linux_sg_dat.la ../../../libltfs/libaltfs.la
libchanger_sg_la_LIBADD  = ../../../libltfs/libaltfs.la
libchanger_sg_la_LDFLAGS = -avoid-version -module @AM_LDFLAGS@ ../../../../messages/libchanger_linux_sg_dat.la
libchanger_sg_la_CPPFLAGS = @AM_CPPFLAGS@ @AM_EXTRA_CPPFLAGS@ -I ../../.. -I ../..

smc.c:
	ln -s ../../smc.c ./smc.c

smc_sense.c:
	ln -s ../../smc_sense.c ./smc_sense.c

clean-local:
	rm -f smc.c smc_sense.c

install-exec-hook:
	mkdir -p $(DESTDIR)$(libdir)/altfs
	for f in $(lib_LTLIBRARIES); do rm -f $(DESTDIR)$(libdir)/$$f; done
	for f in $(BASENAMES); do mv $(DESTDIR)$(libdir)/$$f* $(DESTDIR)$(libdir)/altfs; done
