#!/usr/bin/perl

# Copyright markers:
#   OO_Copyright_BEGIN/END - IBM only (original files, see below)
#   OA_Copyright_BEGIN/END - IBM + Aurora (original files Aurora has modified)
#   AA_Copyright_BEGIN/END - Aurora only (new files)
#
# An original file changes from OO to OA when the non-mechanical changes made to
# it since the fork exceed about 15 lines in total. The rule is described in
# docs/developer/CODING_STYLE.md ("Preamble").
#
# The IBM line of an OO or OA file is kept as it is found in the file: its years
# are those of IBM's work and are not updated here.

$COPYRIGHT_IBM_DEFAULT = "Copyright 2010, 2020 IBM Corp. All rights reserved.";
$COPYRIGHT_AURORA      = "Copyright 2026,      Aurora Tape Project contributors. All rights reserved.";

@license_body = (
        "",
        "Redistribution and use in source and binary forms, with or without",
        " modification, are permitted provided that the following conditions",
        "are met:",
        "1. Redistributions of source code must retain the above copyright",
        "   notice, this list of conditions and the following disclaimer.",
        "2. Redistributions in binary form must reproduce the above copyright",
        "   notice, this list of conditions and the following disclaimer in the",
        "documentation and/or other materials provided with the distribution.",
        "3. Neither the name of the copyright holder nor the names of its",
        "   contributors may be used to endorse or promote products derived from",
        "   this software without specific prior written permission.",
        "",
        "THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS ``AS IS''",
        "AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE",
        "IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE",
        "ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE",
        "LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR",
        "CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF",
        "SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS",
        "INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN",
        "CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)",
        "ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE",
        "POSSIBILITY OF SUCH DAMAGE.",
        "",
        "",
        );

sub print_copyright
{
    *FILE   = $_[0];
    $prefix = $_[1];
    $mode   = $_[2];
    $ibm    = $_[3];

    my @holders;
    if ($mode eq "OO") {
        @holders = ($ibm);
    } elsif ($mode eq "OA") {
        @holders = ($ibm, $COPYRIGHT_AURORA);
    } elsif ($mode eq "AA") {
        @holders = ($COPYRIGHT_AURORA);
    }

    my @copyright = ("", "", @holders, @license_body);

    foreach $line ( @copyright ) {
        $p = "$prefix$line";
        $p =~ s/\s+$//;
        print FILE "$p\n";
    }
}

if ($ARGV[0] =~ /replace_copyright.pl/) {
    exit 0
}

$org_file_name = "$ARGV[0].org";
$in_copyright = 0;

rename($ARGV[0], $org_file_name) || die "Cannot rename $ARGV[0]";

open(ORG, "<$org_file_name") || die "Cannot open $org_file_name";
open(NEW, ">$ARGV[0]") || die "Cannot open $ARGV[0]";

while (<ORG>) {
    if ($in_copyright == 0) {
        if ($_ =~ /^(\s*\S+\s*)(OO|OA|AA)_Copyright_BEGIN/ || $_ =~ /^()(OO|OA|AA)_Copyright_BEGIN/) {
            $in_copyright = 1;
            $prefix = $1;
            $mode = $2;
            $ibm = "";
            print "Start copyright section ($mode): $ARGV[0]\n";
            print "Prefix = \"$prefix\"\n";
            print NEW $_;
            next;
        }
    } else {
        if ($_ =~ /(Copyright\s.*\bIBM Corp\..*?)\s*$/) {
            $ibm = $1;
        } elsif ($_ =~ /^(\s*\S+\s*)(OO|OA|AA)_Copyright_END/ || $_ =~ /^(OO|OA|AA)_Copyright_END/) {
            if ($ibm eq "" && $mode ne "AA") {
                print "No IBM copyright line found, using the default: $ARGV[0]\n";
                $ibm = $COPYRIGHT_IBM_DEFAULT;
            }
            print_copyright(*NEW, $prefix, $mode, $ibm);
            $in_copyright = 0;
            print "End copyright section: $ARGV[0]\n";
        }
    }

    if ($in_copyright == 0) {
        $_ =~ s/([Ll])ong ([Tt])erm ([Ff])ile ([Ss])ystem/$1inear $2ape $3ile $4ystem/g;
        print NEW $_;
    }
}

close(ORG);
close(NEW);

unlink($org_file_name);
