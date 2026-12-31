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
** FILE NAME:       xml_reader_libltfs.c
**
** DESCRIPTION:     XML parser routines for Indexes and Labels.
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

#include <libxml/xmlstring.h>
#include <libxml/xmlreader.h>

#include "ltfs.h"
#include "xml_libltfs.h"
#include "fs.h"
#include "tape.h"
#include "base64.h"
#include "pathname.h"
#include "index_criteria.h"
#include "arch/time_internal.h"

/* LTFS index version checks */
#define IDX_VERSION_SPARSE     MAKE_LTFS_VERSION(2,0,0)
#define IDX_VERSION_BACKUPTIME MAKE_LTFS_VERSION(2,0,0)
#define IDX_VERSION_UID        MAKE_LTFS_VERSION(2,0,0)

/**************************************************************************************
 * Local Functions
 **************************************************************************************/

/* Local functions for common parser setting */

/**
 * Make a percent encoded string
 * @param new_name encoded string with memory allocation on success, to free the allocated
 * 	               memory is caller responsibility
 * @param name original text to encode
 * @return 0 on success or a negative value on error.
 */
static int decode_entry_name(char **new_name, const char *name)
{
	int len;
	char *tmp_name;
	char buf_decode[3];
	bool encoded = false;
	int i = 0, j = 0;

	CHECK_ARG_NULL(name, -LTFS_NULL_ARG);

	/* Always, length must be shorter than original but allocate null termination space */
	len = strlen(name);
	tmp_name = malloc((len * sizeof(UChar)) + 1);
	buf_decode[2] = '\0';

	while (i < len) {
		if (name[i] == '%' && i < (len - 2)) {
			encoded = true;
			i++;
			continue;
		}

		if (encoded) {
			buf_decode[0] = name[i];
			buf_decode[1] = name[i+1];
			tmp_name[j] = (int)strtol(buf_decode, NULL, 16);
			encoded = false;

			/*
			 * '/' (0x2f) and '\0' (0x00) cannot be a part of a name. Revert them to the
			 * percent encoded string for supporting bad manner writer
			 */
			if (tmp_name[j] == '/' || tmp_name[j] == 0x00) {
				tmp_name[j] = '%';
				tmp_name[j+1] = buf_decode[0];
				tmp_name[j+2] = buf_decode[1];
				j+=2;
				ltfsmsg(ALX0103I, name);
			}

			i+=2;
		} else {
			tmp_name[j] = name[i];
			i++;
		}

		/*
		 * A literal '/' cannot be a part of a name, replace it with '_' for supporting bad
		 * manner writer
		 */
		if (tmp_name[j] == '/') {
			tmp_name[j] = '_';
			ltfsmsg(ALX0122I, name);
		}

		j++;
	}
	tmp_name[j] = '\0';

	*new_name = strdup(tmp_name);
	free(tmp_name);

	return 0;
}

/**
 * Parse a nametype element on LTFS format spec
 */
static int _xml_parse_nametype(xmlTextReaderPtr reader, struct ltfs_name *n, bool target)
{
	const char name[] = "nametype", *value;
	char *decoded_name, *encoded_name, *encode;
	int empty, ret = -1;

	encode = (char *)xmlTextReaderGetAttribute(reader, BAD_CAST "percentencoded");
	if (encode && !strcmp(encode, "true")) {
		n->percent_encode = true;
	} else {
		n->percent_encode = false;
	}

	/* Free up encode attribute allocated by xmlTextReaderGetAttribute() */
	if (encode) free(encode);

	get_tag_text();

	encoded_name = strdup(value);
	if (!encoded_name) {
		ltfsmsg(ALC0002E, __FUNCTION__);
		return -LTFS_NO_MEMORY;
	}

	if (n->percent_encode) {
		decode_entry_name(&decoded_name, encoded_name);
		free(encoded_name);
	} else {
		decoded_name = encoded_name;
	}

	if (target)
		ret = xml_parse_target(&n->name, decoded_name);
	else
		ret = xml_parse_filename(&n->name, decoded_name);

	if (ret < 0) {
		if (n->name) {
			free(n->name);
			n->name = NULL;
		}
	}

	free(decoded_name);

	return ret;
}

static int _xml_parse_nametype_allow_zero_length(xmlTextReaderPtr reader, struct ltfs_name *n, bool target)
{
	const char name[] = "nametype", *value;
	char *decoded_name, *encoded_name, *encode;
	int empty, ret = -1;

	encode = (char *)xmlTextReaderGetAttribute(reader, BAD_CAST "percentencoded");
	if (encode && !strcmp(encode, "true")) {
		n->percent_encode = true;
	} else {
		n->percent_encode = false;
	}

	/* Free up encode attribute allocated by xmlTextReaderGetAttribute() */
	if (encode) free(encode);

	get_tag_text_allow_zero_length();

	if (!strlen(value)) {
		n->name           = NULL;
		n->percent_encode = false;
		return 0;
	}

	encoded_name = strdup(value);
	if (!encoded_name) {
		ltfsmsg(ALC0002E, __FUNCTION__);
		return -LTFS_NO_MEMORY;
	}

	if (n->percent_encode) {
		decode_entry_name(&decoded_name, encoded_name);
		free(encoded_name);
	} else {
		decoded_name = encoded_name;
	}

	if (target)
		ret = xml_parse_target(&n->name, decoded_name);
	else
		ret = xml_parse_filename(&n->name, decoded_name);

	if (ret < 0) {
		if (n->name) {
			free(n->name);
			n->name = NULL;
		}
	}

	free(decoded_name);

	return ret;
}

/**
 * Verify that a given string really does represent a partition (single character, a-z).
 *
 * @return 0 on success or -1 on error (intentionally -1)
 */
static int _xml_parse_partition(const char *val)
{
	CHECK_ARG_NULL(val, -LTFS_NULL_ARG);

	if (strlen(val) != 1 || val[0] < 'a' || val[0] > 'z') {
		ltfsmsg(ALX0039E, val);
		return -1;
	}

	return 0;
}

/**
 * Parse a version number of the form X.Y from a string.
 * @param version_str String to parse
 * @param major Outputs the major version number X
 * @param minor Outputs the minor version number Y
 * @return 0 on success or a negative value on error.
 */
static int _xml_parse_version(const char *version_str, int *version_int)
{
	const char *y_str, *z_str, *tmp;

	CHECK_ARG_NULL(version_str, -LTFS_NULL_ARG);
	CHECK_ARG_NULL(version_int, -LTFS_NULL_ARG);

	/* Legacy index version 1.0 */
	if (! strcmp(version_str, "1.0")) {
		*version_int = MAKE_LTFS_VERSION(1,0,0);
		return 0;
	}

	tmp = version_str;
	while (*tmp && *tmp >= '0' && *tmp <= '9')
		++tmp;
	if (tmp == version_str || *tmp != '.')
		return -LTFS_BAD_ARG;
	y_str = ++tmp;
	while (*tmp && *tmp >= '0' && *tmp <= '9')
		++tmp;
	if (tmp == y_str || *tmp != '.')
		return -LTFS_BAD_ARG;
	z_str = ++tmp;
	while (*tmp && *tmp >= '0' && *tmp <= '9')
		++tmp;
	if (tmp == z_str || *tmp != '\0')
		return -LTFS_BAD_ARG;

	*version_int = MAKE_LTFS_VERSION(atoi(version_str), atoi(y_str), atoi(z_str));
	return 0;
}

/**
 * libxml2 error handler that says nothing: used for the reads that probe
 * tape blocks for an index, where a block that is not XML is expected.
 */
static void _xml_reader_quiet(void *arg, const char *msg, xmlParserSeverities severity,
							  xmlTextReaderLocatorPtr locator)
{
	(void) arg;
	(void) msg;
	(void) severity;
	(void) locator;
}

/**
 * Start parsing an XML stream by checking the encoding and version.
 */
static int _xml_parser_init(xmlTextReaderPtr reader, const char *top_name, int *idx_version,
							int min_version, int max_version)
{
	const char *name, *encoding;
	char *value;
	int type, ver, ret;

	ret = xml_next_tag(reader, "", &name, &type);
	if (ret < 0)
		return ret;

	if (strcmp(name, top_name)) {
		if ( !strcmp(top_name, "ltfsindex") && !strcmp(name, "ltfsincrementalindex")) {
			ltfsmsg(ALX0118I);
			return -LTFS_XML_INC_INDEX;
		}

		ltfsmsg(ALX0024E, name);
		return -LTFS_XML_WRONG_TOPTAG;
	}

	/* reject this XML file if it isn't UTF-8 */
	encoding = (const char *)xmlTextReaderConstEncoding(reader);
#ifdef XML_NULL_ENCODING_AS_UTF8
	/* libxml2 2.12.5 does not report the declared encoding before the end of the
	 * document (#351). Built with --enable-xml-null-encoding-as-utf8, an encoding
	 * that is not reported is taken as UTF-8, the one the LTFS format requires. */
	if (! encoding)
		encoding = "UTF-8";
#endif
	if (! encoding || strcmp(encoding, "UTF-8")) {
		ltfsmsg(ALX0025E, encoding);
		return -LTFS_XML_WRONG_ENCODING;
	}

	/* check the version attribute of the top-level tag */
	value = (char *)xmlTextReaderGetAttribute(reader, BAD_CAST "version");
	if (! value) {
		ltfsmsg(ALX0026E);
		return -LTFS_XML_TOP_ATTR_FAIL;
	}
	if (_xml_parse_version(value, &ver) < 0) {
		ltfsmsg(ALX0027E, value);
		return -LTFS_UNSUPPORTED_INDEX_VERSION;
	}
	if (ver < min_version || ver > max_version) {
		ltfsmsg(ALX0028E, top_name, value);
		free(value);
		return -LTFS_UNSUPPORTED_INDEX_VERSION;
	}
	*idx_version = ver;
	free(value);

	return 0;
}

/* Local functions for LTFS label parsing */

/**
 * Parse a partition location from a label.
 *
 * @return 0 on success or -1 on error (intentionally -1)
 */
static int _xml_parse_label_location(xmlTextReaderPtr reader, struct ltfs_label *label)
{
	declare_parser_vars("location");
	declare_tracking_arrays(1, 0);

	while (true) {
		get_next_tag();

		if (! strcmp(name, "partition")) {
			check_required_tag(0);
			get_tag_text();
			if (_xml_parse_partition(value) < 0)
				return -1;
			label->this_partition = value[0];
			check_tag_end("partition");

		} else
			ignore_unrecognized_tag();
	}

	check_required_tags();
	return 0;
}

/**
 * Parse a partition map from an XML file, storing it in the given label structure.
 *
 * @return 0 on success or -1 on error (intentionally -1)
 */
static int _xml_parse_partition_map(xmlTextReaderPtr reader, struct ltfs_label *label)
{
	declare_parser_vars("partitions");
	declare_tracking_arrays(2, 0);

	while (true) {
		get_next_tag();

		if (! strcmp(name, "index")) {
			check_required_tag(0);
			get_tag_text();
			if (_xml_parse_partition(value) < 0)
				return -1;
			label->partid_ip = value[0];
			check_tag_end("index");

		} else if (! strcmp(name, "data")) {
			check_required_tag(1);
			get_tag_text();
			if (_xml_parse_partition(value) < 0)
				return -1;
			label->partid_dp = value[0];
			check_tag_end("data");

		} else
			ignore_unrecognized_tag();
	}

	check_required_tags();
	return 0;
}

/**
 * Parse an XML label, populating the given label data structure.
 */
static int _xml_parse_label(xmlTextReaderPtr reader, struct ltfs_label *label)
{
	unsigned long long value_int;
	declare_parser_vars("ltfslabel");
	declare_tracking_arrays(7, 0);

	/* start the parser: find top-level "label" tag, check version and encoding */
	ret = _xml_parser_init(reader, parent_tag, &label->version,
						   LTFS_LABEL_VERSION_MIN, LTFS_LABEL_VERSION_MAX);
	if (ret < 0)
		return ret;

	/* parse label contents */
	while (true) {
		get_next_tag();

		if (! strcmp(name, "creator")) {
			check_required_tag(0);
			get_tag_text();
			if (label->creator)
				free(label->creator);
			label->creator = strdup(value);
			if (! label->creator) {
				ltfsmsg(ALC0002E, name);
				return -LTFS_NO_MEMORY;
			}
			check_tag_end("creator");

		} else if (! strcmp(name, "formattime")) {
			check_required_tag(1);
			get_tag_text();
			ret = xml_parse_time(true, value, &label->format_time);
			if (ret < 0) {
				ltfsmsg(ALX0108E, "formattime");
				return -LTFS_XML_WRONG_FTIME_L;
			} else if (ret == LTFS_TIME_OUT_OF_RANGE)
				ltfsmsg(ALX0083W, "formattime", value);
			check_tag_end("formattime");

		} else if (! strcmp(name, "volumeuuid")) {
			check_required_tag(2);
			get_tag_text();
			if (xml_parse_uuid(label->vol_uuid, value) < 0) {
				ltfsmsg(ALX0108E, "volumeuuid");
				return -LTFS_XML_WRONG_UUID;
			}
			check_tag_end("volumeuuid");

		} else if (! strcmp(name, "location")) {
			check_required_tag(3);
			assert_not_empty();
			if (_xml_parse_label_location(reader, label) < 0) {
				ltfsmsg(ALX0108E, "location");
				return -LTFS_XML_WRONG_LOC;
			}

		} else if (! strcmp(name, "partitions")) {
			check_required_tag(4);
			assert_not_empty();
			if (_xml_parse_partition_map(reader, label) < 0) {
				ltfsmsg(ALX0108E, "partitions");
				return -LTFS_XML_WRONG_PART_MAP;
			}

		} else if (! strcmp(name, "blocksize")) {
			check_required_tag(5);
			get_tag_text();
			if (xml_parse_ull(&value_int, value) < 0 || value_int == 0) {
				ltfsmsg(ALX0029E, value);
				return -LTFS_XML_WRONG_BLOCKSIZE;
			}
			label->blocksize = value_int;
			check_tag_end("blocksize");

		} else if (! strcmp(name, "compression")) {
			check_required_tag(6);
			get_tag_text();
			if (xml_parse_bool(&label->enable_compression, value) < 0) {
				ltfsmsg(ALX0108E, "compression");
				return -LTFS_XML_WRONG_COMP;
			}
			check_tag_end("compression");

		} else
			ignore_unrecognized_tag();
	}

	check_required_tags();
	return 0;
}

/* Local functions for LTFS index parsing */

/**
 * Parse index partition criteria.
 */
static int _xml_parse_ip_criteria(xmlTextReaderPtr reader, struct ltfs_index *idx)
{
	unsigned long long value_int;
	int num_patterns = 0;
	declare_parser_vars("indexpartitioncriteria");
	declare_tracking_arrays(1, 0);

	/* clear the glob pattern list first */
	index_criteria_free(&idx->original_criteria);
	index_criteria_free(&idx->index_criteria);

	/* We have a policy. */
	idx->original_criteria.have_criteria = true;

	while (true) {
		get_next_tag();

		if (! strcmp(name, "size")) {
			check_required_tag(0);
			get_tag_text();
			if (xml_parse_ull(&value_int, value) < 0) {
				ltfsmsg(ALX0031E, value);
				return -LTFS_XML_WRONG_POLICY;
			}
			idx->original_criteria.max_filesize_criteria = value_int;
			check_tag_end("size");

		} else if (! strcmp(name, "name")) {

			++num_patterns;
			/* quite inefficient, but the number of patterns should be small. */
			idx->original_criteria.glob_patterns = realloc(idx->original_criteria.glob_patterns,
														   (num_patterns + 1) * sizeof(struct ltfs_name));

			if (_xml_parse_nametype(reader,
									&idx->original_criteria.glob_patterns[num_patterns - 1],
									false) < 0) {
				--num_patterns;
			}

			idx->original_criteria.glob_patterns[num_patterns].name = NULL;

			check_tag_end("name");

		} else
			ignore_unrecognized_tag();
	}

	/* Make an active copy of these index criteria. The caller can override idx->index_criteria
	 * later without affecting the criteria stored in future indexes (idx->original_criteria). */
	if (index_criteria_dup_rules(&idx->index_criteria, &idx->original_criteria) < 0) {
		/* Could not duplicate index criteria rules */
		ltfsmsg(ALX0002E);
		return -LTFS_NO_MEMORY;
	}

	check_required_tags();
	return 0;
}

/**
 * Parse a data placement policy.
 */
static int _xml_parse_policy(xmlTextReaderPtr reader, struct ltfs_index *idx)
{
	declare_parser("dataplacementpolicy");
	declare_tracking_arrays(1, 0);

	/* parse the contents of the policy tag */
	while (true) {
		get_next_tag();

		if (! strcmp(name, "indexpartitioncriteria")) {
			check_required_tag(0);
			assert_not_empty();
			ret = _xml_parse_ip_criteria(reader, idx);
			if (ret < 0)
				return ret;

		} else
			ignore_unrecognized_tag();
	}

	check_required_tags();
	return 0;
}

/**
 * Parse an extent from an XML source, appending it to the given dentry's extent list.
 */
static int _xml_parse_one_extent(xmlTextReaderPtr reader, int idx_version, struct dentry *d)
{
	unsigned long long value_int;
	struct extent_info *xt, *xt_last;
	declare_parser_vars("extent");
	declare_tracking_arrays(5, 0);

	xt = calloc(1, sizeof(struct extent_info));
	if (!xt) {
		ltfsmsg(ALC0002E, __FUNCTION__);
		return -LTFS_NO_MEMORY;
	}

	while (true) {
		get_next_tag();

		if (! strcmp(name, "partition")) {
			check_required_tag(0);
			get_tag_text();
			if (_xml_parse_partition(value) < 0) {
				free(xt);
				return -LTFS_XML_WRONG_PART;
			}
			xt->start.partition = value[0];
			check_tag_end("partition");

		} else if (! strcmp(name, "startblock")) {
			check_required_tag(1);
			get_tag_text();
			if (xml_parse_ull(&value_int, value) < 0) {
				free(xt);
				return -LTFS_XML_WRONG_START_BLK;
			}
			xt->start.block = value_int;
			check_tag_end("startblock");

		} else if (! strcmp(name, "byteoffset")) {
			check_required_tag(2);
			get_tag_text();
			if (xml_parse_ull(&value_int, value) < 0) {
				free(xt);
				return -LTFS_XML_WRONG_OFFSET;
			}
			xt->byteoffset = value_int;
			check_tag_end("byteoffset");

		} else if (! strcmp(name, "bytecount")) {
			check_required_tag(3);
			get_tag_text();
			if (xml_parse_ull(&value_int, value) < 0) {
				free(xt);
				return -LTFS_XML_WRONG_BYTE_CNT;
			}
			xt->bytecount = value_int;
			check_tag_end("bytecount");

		} else if (idx_version >= IDX_VERSION_SPARSE && ! strcmp(name, "fileoffset")) {
			check_required_tag(4);
			get_tag_text();
			if (xml_parse_ull(&value_int, value) < 0) {
				free(xt);
				return -LTFS_XML_WRONG_FILE_OFST;
			}
			xt->fileoffset = value_int;
			check_tag_end("fileoffset");

		} else
			ignore_unrecognized_tag();
	}

	/* For older index versions, set fileoffset at the end of the previous extent */
	if (idx_version < IDX_VERSION_SPARSE) {
		check_required_tag(4);
		if (TAILQ_EMPTY(&d->extentlist))
			xt->fileoffset = 0;
		else {
			xt_last = TAILQ_LAST(&d->extentlist, extent_struct);
			xt->fileoffset = xt_last->fileoffset + xt_last->bytecount;
		}
	}

	check_required_tags();

	/* Add extent to the extent list, performing appropriate reordering if necessary.
	 * Also make sure the new extent does not overlap with any existing extents. */
	if (TAILQ_EMPTY(&d->extentlist))
		TAILQ_INSERT_TAIL(&d->extentlist, xt, list);
	else {
		bool xt_used = false;
		TAILQ_FOREACH_REVERSE(xt_last, &d->extentlist, extent_struct, list) {
			if (xt_last->fileoffset + xt_last->bytecount <= xt->fileoffset) {
				TAILQ_INSERT_AFTER(&d->extentlist, xt_last, xt, list);
				xt_used = true;
				break;
			} else if (xt->fileoffset + xt->bytecount > xt_last->fileoffset) {
				/* Overlap error */
				ltfsmsg(ALX0076E);
				free(xt);
				return -LTFS_XML_EXT_OVERLAP;
			}
		}
		if (! xt_used)
			TAILQ_INSERT_HEAD(&d->extentlist, xt, list);
	}

	d->realsize += xt->bytecount;

	if (d->vol) {
		d->used_blocks += ((xt->byteoffset + xt->bytecount) / d->vol->label->blocksize);
		if ((xt->byteoffset + xt->bytecount) % d->vol->label->blocksize)
			d->used_blocks++;
	}

	return 0;
}

/**
 * Parse a file's extent list.
 */
static int _xml_parse_extents(xmlTextReaderPtr reader, int idx_version, struct dentry *d)
{
	declare_parser("extentinfo");
	declare_tracking_arrays(0, 0);

	while (true) {
		get_next_tag();

		if (! strcmp(name, "extent")) {
			assert_not_empty();
			ret = _xml_parse_one_extent(reader, idx_version, d);
			if (ret < 0)
				return ret;

		} else
			ignore_unrecognized_tag();
	}

	check_required_tags();
	return 0;
}

/**
 * Parse a single extended attribute, appending it to the xattr list of the given dentry.
 */
static int _xml_parse_one_xattr(xmlTextReaderPtr reader, struct dentry *d)
{
	char *xattr_type;
	struct xattr_info *xattr = NULL;
	declare_parser_vars("xattr");
	declare_tracking_arrays(2, 0);

	xattr = calloc(1, sizeof(struct xattr_info));
	if (! xattr) {
		ltfsmsg(ALC0002E, __FUNCTION__);
		return -LTFS_NO_MEMORY;
	}

	while (true) {
		get_next_tag();

		if (! strcmp(name, "key")) {
			check_required_tag(0);

			/* Allow slash in xattr key */
			ret = _xml_parse_nametype(reader, &xattr->key, true);
			if (ret < 0) {
				ltfsmsg(ALX0109W, d->name.name);
				free(xattr);
				xattr = NULL;
			}

			check_tag_end("key");

		} else if (! strcmp(name, "value")) {
			check_required_tag(1);

			xattr_type = (char *)xmlTextReaderGetAttribute(reader, BAD_CAST "type");
			if (xattr_type && strcmp(xattr_type, "text") && strcmp(xattr_type, "base64")) {
				ltfsmsg(ALX0033E, xattr_type);
				free(xattr);
				return -LTFS_XML_XATTR_TYPE;
			}

			check_empty();
			if (xattr) {
				if (empty == 0) {
					ret = xml_scan_text(reader, &value);
					if (ret < 0) {
						free(xattr->key.name);
						free(xattr);
						return ret;
					}

					if (! xattr_type || ! strcmp(xattr_type, "text")) {
						xattr->value = strdup(value);
						if (! xattr->value) {
							ltfsmsg(ALC0002E, __FUNCTION__);
							free(xattr->key.name);
							free(xattr);
							return -LTFS_NO_MEMORY;
						}
						xattr->size = strlen(value);
					} else { /* base64 */
						xattr->size = base64_decode((const unsigned char *)value, strlen(value),
													(unsigned char **)(&xattr->value));
						if (xattr->size == 0) {
							ltfsmsg(ALX0034E);
							free(xattr->key.name);
							free(xattr);
							return -LTFS_XML_XATTR_SIZE;
						}
					}
					if (strlen(value) > 0)
						check_tag_end("value");
				} else {
					xattr->value = NULL;
					xattr->size = 0;
				}
			}
			free(xattr_type);
		} else
			ignore_unrecognized_tag();
	}

	check_required_tags();

	if (xattr) {
		TAILQ_INSERT_TAIL(&d->xattrlist, xattr, list);

		if (!strcmp(xattr->key.name, "ltfs.vendor." LTFS_VENDOR_NAME ".immutable") && !strcmp(xattr->value, "1") ) {
			d->is_immutable = true;
		}
		if (!strcmp(xattr->key.name, "ltfs.vendor." LTFS_VENDOR_NAME ".appendonly") && !strcmp(xattr->value, "1") ) {
			d->is_appendonly = true;
		}
	}

	return 0;
}

/**
 * Parse extended attributes for a file or directory.
 */
static int _xml_parse_xattrs(xmlTextReaderPtr reader, struct dentry *d)
{
	declare_parser("extendedattributes");
	declare_tracking_arrays(0, 0);

	while (true) {
		get_next_tag();

		if (! strcmp(name, "xattr")) {
			assert_not_empty();
			ret = _xml_parse_one_xattr(reader, d);
			if (ret < 0)
				return ret;

		} else
			ignore_unrecognized_tag();
	}

	check_required_tags();
	return 0;
}

/**
 * Parse a tape offset (a partition tag and a startblock tag) from an XML source.
 *
 * @param reader the XML source
 * @param tag name of the tag containing the tape position. This function will read to the end
 *            of that tag, so it is not suitable for reading an extent list (which has other
 *            children that need to be parsed).
 * @param pos pointer to a structure where the offset will be stored
 * @return 0 on success or -1 on error (intentionally -1)
 */
static int _xml_parse_tapepos(xmlTextReaderPtr reader, const char *tag, struct tape_offset *pos)
{
	unsigned long long value_int;
	declare_parser_vars(tag);
	declare_tracking_arrays(2, 0);

	while (true) {
		get_next_tag();

		if (! strcmp(name, "partition")) {
			check_required_tag(0);
			get_tag_text();
			if (_xml_parse_partition(value) < 0)
				return -1;
			pos->partition = value[0];
			check_tag_end("partition");

		} else if (! strcmp(name, "startblock")) {
			check_required_tag(1);
			get_tag_text();
			if (xml_parse_ull(&value_int, value) < 0)
				return -1;
			pos->block = value_int;
			check_tag_end("startblock");

		} else
			ignore_unrecognized_tag();
	}

	check_required_tags();
	return 0;
}

/**
 * Save conflict of symlink, the node which has both symlink and extent
 */
static int _xml_save_symlink_conflict( struct ltfs_index *idx, struct dentry *d)
{
	size_t c = idx->symerr_count + 1;
	struct dentry **err_d;

	err_d = realloc( idx->symlink_conflict, c * sizeof(size_t));
	if (! err_d) {
		ltfsmsg(ALC0002E, __FUNCTION__);
		return -LTFS_NO_MEMORY;
	}
	err_d[c-1] = d;

	idx->symlink_conflict = err_d;
	idx->symerr_count = c;

	return 0;
}

/**
 * Parse a file into the given directory.
 * @param deleted NULL for a full index. For an incremental index, set to true when the entry is
 *                a deletion record (<deleted/>); only the name of the file is valid then.
 */
static int _xml_parse_file(xmlTextReaderPtr reader, struct ltfs_index *idx, struct dentry *dir,
						   struct name_list *filename, bool *deleted)
{
	unsigned long long value_int;
	struct dentry *file;
	struct extent_info *xt_last;
	declare_parser_vars("file");
	declare_tracking_arrays(9, 4);
	bool symlink_flag=false, extent_flag=false, openforwrite=false;

	file = fs_allocate_dentry(dir, NULL, NULL, false, false, false, idx);
	if (! file) {
		ltfsmsg(ALC0002E, __FUNCTION__);
		return -LTFS_NO_MEMORY;
	}

	while (true) {
		get_next_tag();

		if (! strcmp(name, "name")) {
			check_required_tag(0);

			ret = _xml_parse_nametype(reader, &file->name, false);
			if (ret < 0) {
				free(file);
				return ret;
			}

			filename->name = file->name.name;
			filename->d = file;
			check_tag_end("name");

		} else if (!strcmp(name, "length")) {
			check_required_tag(1);
			get_tag_text();
			if (xml_parse_ull(&value_int, value) < 0) {
				ltfsmsg(ALX0110E, "length", file->name.name);
				return -LTFS_XML_WRONG_SIZE;
			}
			file->size = value_int;
			check_tag_end("length");

		} else if (!strcmp(name, "readonly")) {
			check_required_tag(2);
			get_tag_text();
			if (xml_parse_bool(&file->readonly, value) < 0) {
				ltfsmsg(ALX0110E, "readonly", file->name.name);
				return -LTFS_XML_WRONG_RO_F;
			}
			check_tag_end("readonly");

		} else if (!strcmp(name, "modifytime")) {
			check_required_tag(3);
			get_tag_text();
			ret = xml_parse_time(true, value, &file->modify_time);
			if (ret < 0) {
				ltfsmsg(ALX0110E, "modifytime", file->name.name);
				return -LTFS_XML_WRONG_MTIME_F;
			} else if (ret == LTFS_TIME_OUT_OF_RANGE)
				ltfsmsg(ALX0085W, "modifytime", file->name.name, (unsigned long long)file->uid, value);
			check_tag_end("modifytime");

		} else if (!strcmp(name, "creationtime")) {
			check_required_tag(4);
			get_tag_text();
			ret = xml_parse_time(true, value, &file->creation_time);
			if (ret < 0) {
				ltfsmsg(ALX0110E, "creationtime", file->name.name);
				return -LTFS_XML_WRONG_CRTIME_F;
			} else if (ret == LTFS_TIME_OUT_OF_RANGE)
				ltfsmsg(ALX0085W, "creationtime", file->name.name, (unsigned long long)file->uid, value);

			check_tag_end("creationtime");

		} else if (!strcmp(name, "accesstime")) {
			check_required_tag(5);
			get_tag_text();
			ret = xml_parse_time(true, value, &file->access_time);
			if (ret < 0) {
				ltfsmsg(ALX0110E, "accesstime", file->name.name);
				return -LTFS_XML_WRONG_ATIME_F;
			} else if (ret == LTFS_TIME_OUT_OF_RANGE)
				ltfsmsg(ALX0085W, "accesstime", file->name.name, (unsigned long long)file->uid, value);
			check_tag_end("accesstime");

		} else if (!strcmp(name, "changetime")) {
			check_required_tag(6);
			get_tag_text();
			ret = xml_parse_time(true, value, &file->change_time);
			if (ret < 0) {
				ltfsmsg(ALX0110E, "changetime", file->name.name);
				return -LTFS_XML_WRONG_CTIME_F;
			} else if (ret == LTFS_TIME_OUT_OF_RANGE)
				ltfsmsg(ALX0085W, "changetime", file->name.name, (unsigned long long)file->uid, value);
			check_tag_end("changetime");

		} else if (!strcmp(name, "extendedattributes")) {
			check_optional_tag(0);
			check_empty();

			if (empty == 0) {
				ret = _xml_parse_xattrs(reader, file);
				if(ret < 0) {
					ltfsmsg(ALX0110E, "extendedattributes", file->name.name);
					return ret;
				}
			}

		} else if (!strcmp(name, "extentinfo")) {
			check_optional_tag(1);
			check_empty();
			if (empty == 0) {
				ret = _xml_parse_extents(reader, idx->version, file);
				if(ret < 0) {
					ltfsmsg(ALX0110E, "extentinfo", file->name.name);
					return ret;
				}
			} else extent_flag = true;

        } else if (!strcmp(name, "symlink")) {
			check_optional_tag(2);

			ret = _xml_parse_nametype(reader, &file->target, true);
			if (ret < 0) {
				ltfsmsg(ALX0110E, "symlink", file->name.name);
				free(file);
				return ret;
			}

			file->isslink = true;
			symlink_flag = true;

			check_tag_end("symlink");

		} else if (!strcmp(name, "openforwrite")) {
			check_optional_tag(3);
			get_tag_text();
			if (xml_parse_bool(&openforwrite, value) < 0) {
				ltfsmsg(ALX0101W, value, "openforwrite", (unsigned long long)file->uid);
			} else {
				if (openforwrite)
					ltfsmsg(ALX0100I, file->name.name, (unsigned long long)file->uid);
			}
			check_tag_end("openforwrite");

		} else if (idx->version >= IDX_VERSION_UID && ! strcmp(name, UID_TAGNAME)) {
			check_required_tag(7);
			get_tag_text();
			if (xml_parse_ull(&value_int, value) < 0) {
				ltfsmsg(ALX0110E, UID_TAGNAME, file->name.name);
				return -LTFS_XML_WRONG_UID;
			}
			file->uid = value_int;
			if (file->uid > idx->uid_number)
				idx->uid_number = file->uid;
			filename->uid  = file->uid;
			check_tag_end(UID_TAGNAME);
		} else if (! strcmp(name, UID_TAGNAME)) {
			ignore_unrecognized_tag();

		} else if (idx->version >= IDX_VERSION_BACKUPTIME && ! strcmp(name, BACKUPTIME_TAGNAME)) {
			check_required_tag(8);
			get_tag_text();
			ret = xml_parse_time(true, value, &file->backup_time);
			if (ret < 0) {
				ltfsmsg(ALX0110E, BACKUPTIME_TAGNAME, file->name.name);
				return -LTFS_XML_WRONG_BTIME_F;
			} else if (ret == LTFS_TIME_OUT_OF_RANGE)
				ltfsmsg(ALX0085W, "backuptime", file->name.name, (unsigned long long)file->uid, value);

			check_tag_end(BACKUPTIME_TAGNAME);
		} else if (! strcmp(name, BACKUPTIME_TAGNAME)) {
			ignore_unrecognized_tag();

		} else if (deleted && ! strcmp(name, "deleted")) {
			/* Deletion record of an incremental index, it carries nothing but the name */
			*deleted = true;
			if (xml_skip_tag(reader) < 0)
				return -LTFS_XML_SKIP_FAIL;

		} else
			preserve_unrecognized_tag(file);
	}

	if (deleted && *deleted) {
		if (! have_required_tags[0]) {
			ltfsmsg(ALX0007E, parent_tag);
			return -LTFS_XML_NO_REQUIRED_TAG;
		}
		return 0;
	}

	/* For old index versions, allocate a UID */
	if (idx->version < IDX_VERSION_UID) {
		check_required_tag(7);
		file->uid = fs_allocate_uid(idx);
		if (file->uid > idx->uid_number)
			idx->uid_number = file->uid;
		filename->uid  = file->uid;
	}

	/* For old index versions, set backup time equal to creation time */
	if (idx->version < IDX_VERSION_BACKUPTIME) {
		check_required_tag(8);
		file->backup_time = file->creation_time;
	}

	check_required_tags();

	/* check that file size is not shorter than the extent list */
	if (! TAILQ_EMPTY(&file->extentlist)) {
		xt_last = TAILQ_LAST(&file->extentlist, extent_struct);
		if (xt_last->fileoffset + xt_last->bytecount > file->size) {
			ltfsmsg(ALX0032E);
			return -LTFS_XML_EXT_TOO_LONG;
		}
	}

	/* Validate UID: must be nonzero (UID 0 is reserved for the root directory) */
	if (file->uid == 0) {
		ltfsmsg(ALX0078E, file->name.name);
		return -LTFS_XML_WRONG_UID;
	}

	if ( symlink_flag && extent_flag ) {
		ltfsmsg(ALX0080E, file->name.name);
		ret = _xml_save_symlink_conflict(idx, file);
		if (ret < 0) {
			ltfsmsg(ALX0111E, file->name.name);
			return ret;
		}
	}

	return 0;
}

/**
 * Parse a dir into the given directory.
 */

static int _xml_parse_dirtree(xmlTextReaderPtr reader, struct dentry *parent,
							  struct ltfs_index *idx, struct ltfs_volume *vol,
							  struct name_list *dirname); /* Forward reference */

static int _xml_parse_dir_contents(xmlTextReaderPtr reader, struct dentry *dir, struct ltfs_index *idx)
{
	struct name_list *list = NULL, *entry_name = NULL;
	CHECK_ARG_NULL(dir, -LTFS_NULL_ARG);
	declare_parser("contents");
	declare_tracking_arrays(0, 0);

	errno = 0;

	while (true) {
		get_next_tag();

		if (! strcmp(name, "file")) {
			assert_not_empty();
			entry_name = (struct name_list *)malloc(sizeof(struct name_list));
			if (!entry_name) {
				ltfsmsg(ALC0002E, "_xml_parse_dir_contents: file");
				return -LTFS_NO_MEMORY;
			}
			ret = _xml_parse_file(reader, idx, dir, entry_name, NULL);
			if (ret < 0) {
				free(entry_name);
				return ret;
			}

		} else if (! strcmp(name, "directory")) {
			assert_not_empty();
			entry_name = (struct name_list *)malloc(sizeof(struct name_list));
			if (!entry_name) {
				ltfsmsg(ALC0002E, "_xml_parse_dir_contents: dir");
				return -LTFS_NO_MEMORY;
			}
			ret = _xml_parse_dirtree(reader, dir, idx, dir->vol, entry_name);
			if (ret < 0) {
				free(entry_name);
				return ret;
			}

		} else {
			ignore_unrecognized_tag();
			entry_name = NULL;
		}

		if (!strcmp(name, "file") || (!strcmp(name, "directory") && !(!dir && idx->root))) {
			/* Make temporal hash table whose key is dentry name */
			HASH_ADD_KEYPTR(hh, list, entry_name->name, strlen(entry_name->name), entry_name);
			if (errno == ENOMEM) {
				struct name_list *list_ptr, *list_tmp;

				HASH_ITER(hh, list, list_ptr, list_tmp) {
					HASH_DEL(list, list_ptr);
					free(list_ptr);
				}

				ltfsmsg(ALC0002E, "_xml_parse_dir_contents: add key");
				free(entry_name);

				return -LTFS_NO_MEMORY;
			}
		} else {
			free(entry_name);
			entry_name = NULL;
		}
	}

	/* At first, update platform_safe_name without replacing invalid chars in the directory.
	   The file or directory of which name contains invalid char is skipped in this step.
	   After that update platfrom_safe_name regarding skipped file or directory as the second
	   step. These steps make a prioritization of name mangling.*/
	ret = fs_update_platform_safe_names(dir, idx, list);
	if (ret < 0) {
		return ret;
	}

	check_required_tags();
	return 0;
}

/**
 * Parse a directory tree from the given XML source into the given index data structure.
 * @param reader the XML source
 * @param parent Directory where the new subdirectory should be created, or NULL to populate the
 *               root dentry.
 * @param idx LTFS index data
 * @param vol LTFS volume to which the index belongs. May be NULL.
 * @return 0 on success or a negative value on error
 */
static int _xml_parse_dirtree(xmlTextReaderPtr reader, struct dentry *parent,
							  struct ltfs_index *idx, struct ltfs_volume *vol,
							  struct name_list *dirname)
{
	unsigned long long value_int;
	struct dentry *dir;

	declare_parser_vars("directory");
	declare_tracking_arrays(9, 1);

	if (! parent && idx->root) {
		dir = idx->root;
		dir->vol = vol;
	} else {
		dir = fs_allocate_dentry(parent, NULL, NULL, true, false, false, idx);
		if (! dir) {
			ltfsmsg(ALC0002E, __FUNCTION__);
			return -LTFS_NO_MEMORY;
		}
		if (! parent) {
			idx->root = dir;
			dir->vol = vol;
			++dir->link_count;
		}
	}

	while (true) {
		get_next_tag();

		if (!strcmp(name, "name")) {
			check_required_tag(0);

			if (parent) {
				ret = _xml_parse_nametype(reader, &dir->name, false);
				if (ret < 0) {
					ltfsmsg(ALX0112E, "name", parent->name.name);
					free(dir);
					return ret;
				}
				dirname->name = dir->name.name;
				dirname->d = dir;

				check_tag_end("name");

			} else {
				/* this is the root directory, so set the volume name */
				check_empty();

				if (empty > 0) {
					idx->volume_name.percent_encode = false;
					idx->volume_name.name = NULL;
				} else {
					ret = _xml_parse_nametype_allow_zero_length(reader, &idx->volume_name, false);
					if (ret < 0) {
						ltfsmsg(ALX0112E, "name", "/");
						return ret;
					}

					if (idx->volume_name.name)
						check_tag_end("name");
				}
			}

		} else if (!strcmp(name, "readonly")) {
			check_required_tag(1);
			get_tag_text();
			if (xml_parse_bool(&dir->readonly, value) < 0) {
				ltfsmsg(ALX0112E, "readonly", dir->name.name);
				return -LTFS_XML_WRONG_RO_DIR;
			}
			check_tag_end("readonly");

		} else if (!strcmp(name, "modifytime")) {
			check_required_tag(2);
			get_tag_text();
			ret = xml_parse_time(true, value, &dir->modify_time);
			if (ret < 0) {
				ltfsmsg(ALX0112E, "modifytime", dir->name.name);
				return -LTFS_XML_WRONG_MTIME_DIR;
			} else if (ret == LTFS_TIME_OUT_OF_RANGE)
				ltfsmsg(ALX0085W, "updatetime", dir->name.name, (unsigned long long)dir->uid, value);

			check_tag_end("modifytime");

		} else if (!strcmp(name, "creationtime")) {
			check_required_tag(3);
			get_tag_text();
			ret = xml_parse_time(true, value, &dir->creation_time);
			if (ret < 0) {
				ltfsmsg(ALX0112E, "creationtime", dir->name.name);
				return -LTFS_XML_WRONG_CRTIME_DIR;
			} else if (ret == LTFS_TIME_OUT_OF_RANGE)
				ltfsmsg(ALX0085W, "creationtime", dir->name.name, (unsigned long long)dir->uid, value);

			check_tag_end("creationtime");

		} else if (!strcmp(name, "accesstime")) {
			check_required_tag(4);
			get_tag_text();
			ret = xml_parse_time(true, value, &dir->access_time);
			if (ret < 0) {
				ltfsmsg(ALX0112E, "accesstime", dir->name.name);
				return -LTFS_XML_WRONG_CTIME_DIR;
			} else if (ret == LTFS_TIME_OUT_OF_RANGE)
				ltfsmsg(ALX0085W, "accesstime", dir->name.name, (unsigned long long)dir->uid, value);

			check_tag_end("accesstime");

		} else if (!strcmp(name, "changetime")) {
			check_required_tag(5);
			get_tag_text();
			ret = xml_parse_time(true, value, &dir->change_time);
			if (ret < 0) {
				ltfsmsg(ALX0112E, "changetime", dir->name.name);
				return -LTFS_XML_WRONG_CTIME_DIR;
			} else if (ret == LTFS_TIME_OUT_OF_RANGE)
				ltfsmsg(ALX0085W, "changetime", dir->name.name, (unsigned long long)dir->uid, value);

			check_tag_end("changetime");

		} else if (!strcmp(name, "contents")) {
			check_required_tag(6);
			check_empty();
			if (empty == 0) {
				ret = _xml_parse_dir_contents(reader, dir, idx);
				if (ret < 0)
					return ret;
			}

		} else if (!strcmp(name, "extendedattributes")) {
			check_optional_tag(0);
			check_empty();
			if (empty == 0) {
				ret = _xml_parse_xattrs(reader, dir);
				if(ret < 0) {
					ltfsmsg(ALX0112E, "extendedattributes", dir->name.name);
					return ret;
				}
			}

		} else if (idx->version >= IDX_VERSION_UID && ! strcmp(name, UID_TAGNAME)) {
			check_required_tag(7);
			get_tag_text();
			if (xml_parse_ull(&value_int, value) < 0) {
				ltfsmsg(ALX0112E, UID_TAGNAME, dir->name.name);
				return -LTFS_XML_WRONG_UID;
			}
			dir->uid = value_int;
			if (dir->uid > idx->uid_number)
				idx->uid_number = dir->uid;
			if (parent) {
				dirname->uid  = dir->uid;
			}
			check_tag_end(UID_TAGNAME);
		} else if (! strcmp(name, UID_TAGNAME)) {
			ignore_unrecognized_tag();

		} else if (idx->version >= IDX_VERSION_BACKUPTIME && ! strcmp(name, BACKUPTIME_TAGNAME)) {
			check_required_tag(8);
			get_tag_text();
			ret = xml_parse_time(true, value, &dir->backup_time);
			if (ret < 0) {
				ltfsmsg(ALX0112E, BACKUPTIME_TAGNAME, dir->name.name);
				return -LTFS_XML_WRONG_BTIME_DIR;
			} else if (ret == LTFS_TIME_OUT_OF_RANGE)
				ltfsmsg(ALX0085W, "backuptime", dir->name.name, (unsigned long long)dir->uid, value);

			check_tag_end(BACKUPTIME_TAGNAME);
		} else if (! strcmp(name, BACKUPTIME_TAGNAME)) {
			ignore_unrecognized_tag();

		} else
			preserve_unrecognized_tag(dir);
	}

	/* For old index versions, allocate a UID */
	if (idx->version < IDX_VERSION_UID) {
		check_required_tag(7);
		if (parent) {
			dir->uid = fs_allocate_uid(idx);
			if (dir->uid > idx->uid_number)
				idx->uid_number = dir->uid;
			dirname->uid  = dir->uid;
		}
		/* root directory already got assigned UID 1 by fs_allocate_dentry */
	}

	/* For old index versions, set backup time equal to creation time */
	if (idx->version < IDX_VERSION_BACKUPTIME) {
		check_required_tag(8);
		dir->backup_time = dir->creation_time;
	}

	check_required_tags();

	/* Validate UID: root directory must have uid==1, other dentries must have nonzero UID */
	/* TODO: would be nice to verify that there are no UID conflicts */
	if (parent && dir->uid == 1) {
		ltfsmsg(ALX0078E, dir->name.name);
		return -LTFS_XML_INVALID_UID;
	} else if (! parent && dir->uid != 1) {
		ltfsmsg(ALX0077E);
		return -LTFS_XML_INVALID_UID;
	} else if (dir->uid == 0) {
		ltfsmsg(ALX0079E);
		return -LTFS_XML_INVALID_UID;
	}

	return 0;
}

/**
 * Parse an index file from the given source and populate the priv->root virtual dentry tree.
 * with the nodes found during the scanning.
 * @param reader Source of XML data
 * @param idx LTFS index
 * @param skip_dir skip parsing directory and file
 * @param vol LTFS volume to which the index belongs. May be NULL.
 * @return 0 on success or a negative value on error.
 */
static int _xml_parse_schema(xmlTextReaderPtr reader, bool skip_dir,
							 struct ltfs_index *idx, struct ltfs_volume *vol)
{
	unsigned long long value_int;
	declare_parser_vars("ltfsindex");
	declare_tracking_arrays(8, 4);

	/* start the parser: find top-level "index" tag, check version and encoding */
	ret = _xml_parser_init(reader, parent_tag, &idx->version,
						   LTFS_INDEX_VERSION_MIN, LTFS_INDEX_VERSION_MAX);
	if (ret < 0)
		return ret;

	if (idx->version < LTFS_INDEX_VERSION_WRITE_MIN)
		ltfsmsg(ALX0074W,
				LTFS_INDEX_VERSION_WRITE_MIN_STR,
				LTFS_FORMAT_MAJOR(idx->version),
				LTFS_FORMAT_MINOR(idx->version),
				LTFS_FORMAT_REVISION(idx->version));
	else if (idx->version / 100 > LTFS_INDEX_VERSION / 100)
		ltfsmsg(ALX0075W,
				LTFS_INDEX_VERSION_STR,
				LTFS_FORMAT_MAJOR(idx->version),
				LTFS_FORMAT_MINOR(idx->version),
				LTFS_FORMAT_REVISION(idx->version));
	else if (idx->version > LTFS_INDEX_VERSION)
		ltfsmsg(ALX0089W,
				LTFS_INDEX_VERSION_STR,
				LTFS_FORMAT_MAJOR(idx->version),
				LTFS_FORMAT_MINOR(idx->version),
				LTFS_FORMAT_REVISION(idx->version));

	if (idx->commit_message) {
		free(idx->commit_message);
		idx->commit_message = NULL;
	}

	/* parse index file contents */
	while (true) {
		get_next_tag();

		if (! strcmp(name, "creator")) {
			check_required_tag(0);
			get_tag_text();
			if (idx->creator)
				free(idx->creator);
			idx->creator = strdup(value);
			if (! idx->creator) {
				ltfsmsg(ALC0002E, name);
				return -LTFS_NO_MEMORY;
			}
			check_tag_end("creator");

		} else if (! strcmp(name, "volumeuuid")) {
			check_required_tag(1);
			get_tag_text();
			if (xml_parse_uuid(idx->vol_uuid, value) < 0)
				return -LTFS_XML_WRONG_UUID;
			check_tag_end("volumeuuid");

		} else if (! strcmp(name, "generationnumber")) {
			check_required_tag(2);
			get_tag_text();
			if (xml_parse_ull(&value_int, value) < 0) {
				ltfsmsg(ALX0030E, value);
				return -LTFS_XML_WRONG_GEN;
			}
			idx->generation = value_int;
			check_tag_end("generationnumber");

		} else if (! strcmp(name, "updatetime")) {
			check_required_tag(3);
			get_tag_text();
			ret = xml_parse_time(true, value, &idx->mod_time);
			if (ret < 0)
				return -LTFS_XML_WRONG_UTIME;
			else if (ret == LTFS_TIME_OUT_OF_RANGE)
				ltfsmsg(ALX0084W, "updatetime", value);

			check_tag_end("updatetime");

		} else if (! strcmp(name, "location")) {
			check_required_tag(4);
			assert_not_empty();
			if (_xml_parse_tapepos(reader, "location", &idx->selfptr) < 0)
				return -LTFS_XML_WRONG_LOC;

		} else if (! strcmp(name, "allowpolicyupdate")) {
			check_required_tag(5);
			get_tag_text();
			if (xml_parse_bool(&idx->criteria_allow_update, value) < 0)
				return -LTFS_XML_WRONG_PA;
			check_tag_end("allowpolicyupdate");

		} else if (! strcmp(name, "directory")) {
			check_required_tag(6);
			assert_not_empty();
			if (skip_dir) {
				xml_skip_tag(reader);
			} else {
				ret = _xml_parse_dirtree(reader, NULL, idx, vol, NULL);
				if (ret < 0)
					return ret;
			}

		} else if (! strcmp(name, "previousgenerationlocation")) {
			check_optional_tag(0);
			assert_not_empty();
			if (_xml_parse_tapepos(reader, "previousgenerationlocation", &idx->backptr) < 0)
				return -LTFS_XML_WRONG_LOC_PREV;

		} else if (! strcmp(name, "dataplacementpolicy")) {
			check_optional_tag(1);
			assert_not_empty();
			ret = _xml_parse_policy(reader, idx);
			if (ret < 0)
				return ret;

		} else if (! strcmp(name, "comment")) {
			check_optional_tag(2);
			get_tag_text();
			if (strlen(value) > INDEX_MAX_COMMENT_LEN) {
				ltfsmsg(ALX0073E);
				return -LTFS_XML_TOO_LONG_COMMENT;
			}
			idx->commit_message = strdup(value);
			if (! idx->commit_message) {
				ltfsmsg(ALC0002E, "_xml_parse_schema: index comment");
				return -LTFS_NO_MEMORY;
			}
			check_tag_end("comment");

		} else if (! strcmp(name, "volumelockstate")) {
			check_optional_tag(3);
			get_tag_text();

			if (!strcmp(value, "unlocked")) {
				idx->vollock = UNLOCKED_MAM;
			} else if (!strcmp(value, "locked")) {
				idx->vollock = LOCKED_MAM;
			} else if (!strcmp(value, "permlocked")) {
				idx->vollock = PERMLOCKED_MAM;
			}
			check_tag_end("volumelockstate");

		} else if (idx->version >= IDX_VERSION_UID && ! strcmp(name, NEXTUID_TAGNAME)) {
			check_required_tag(7);
			get_tag_text();
			if (xml_parse_ull(&value_int, value) < 0)
				return -LTFS_XML_WRONG_NEXT;
			if (value_int > idx->uid_number)
				idx->uid_number = value_int;
			check_tag_end(NEXTUID_TAGNAME);

		} else if (! strcmp(name, NEXTUID_TAGNAME)) {
			ignore_unrecognized_tag();

		} else
			preserve_unrecognized_tag(idx);
	}

	/* For older index versions, assume we handle UIDs correctly.
	 * The idx->uid_number field is automatically initialized to 1, so it will be set correctly
	 * once all files and directories are parsed. */
	if (idx->version < IDX_VERSION_UID)
		check_required_tag(7);

	check_required_tags();

	if ( idx->symerr_count != 0 ) {
		return -LTFS_SYMLINK_CONFLICT;
	}

	return 0;
}

/* Local functions for parsing dcache */
static int _xml_parse_symlink_target(xmlTextReaderPtr reader, int idx_version, struct dentry *d)
{
	declare_parser_vars_symlinknode("symlink");
	declare_tracking_arrays(1, 0);

	while (true) {
		get_next_tag();

		if (! strcmp(name, "target")) {
			d->isslink = true;
			ret = _xml_parse_nametype(reader, &d->target, true);
			if (ret < 0)
				return ret;
		} else
			ignore_unrecognized_tag();
	}

	return 0;
}

static int _xml_symlinkinfo_from_file(const char *filename, struct dentry *d)
{
	declare_parser_vars_symlink("symlink");
	xmlTextReaderPtr reader;
	xmlDocPtr doc;
	int ret = 0;

	CHECK_ARG_NULL(filename, -LTFS_NULL_ARG);
	CHECK_ARG_NULL(d, -LTFS_NULL_ARG);

	reader = xmlReaderForFile(filename, NULL, XML_PARSE_NOERROR | XML_PARSE_NOWARNING);
	if (! reader) {
		ltfsmsg(ALX0018E, filename);
		return -1;
	}

	/* Workaround for old libxml2 version on OS X 10.5: the method used to preserve
	 * unknown tags modifies the behavior of xmlFreeTextReader so that an additional
	 * xmlDocFree call is required to free all memory. */
	doc = xmlTextReaderCurrentDoc(reader);

	while (true) {
		get_next_tag();
		if (! strcmp(name, "symlink")) {
			ret = _xml_parse_symlink_target(reader, IDX_VERSION_SPARSE, d);
			if (ret < 0) {
				/* XML parser: failed to read extent list from file (%d) */
				ltfsmsg(ALX0069E, ret);
			}
		}
		break;
	}

	if (doc)
		xmlFreeDoc(doc);
	xmlFreeTextReader(reader);

	return ret;
}

/**
 * Parse an extent list from a file and populate provided dentry with the extents read during
 * the scanning.
 *
 * @param filename File name from where to read the extent list from.
 * @param d Dentry where the extents are to be appended to.
 * @return 0 on success or a negative value on error.
 */
static int _xml_extentlist_from_file(const char *filename, struct dentry *d)
{
	declare_extent_parser_vars("extentinfo");
	xmlTextReaderPtr reader;
	xmlDocPtr doc;
	int ret = 0;

	CHECK_ARG_NULL(filename, -LTFS_NULL_ARG);
	CHECK_ARG_NULL(d, -LTFS_NULL_ARG);

	reader = xmlReaderForFile(filename, NULL, XML_PARSE_NOERROR | XML_PARSE_NOWARNING);
	if (! reader) {
		ltfsmsg(ALX0018E, filename);
		return -1;
	}

	/* Workaround for old libxml2 version on OS X 10.5: the method used to preserve
	 * unknown tags modifies the behavior of xmlFreeTextReader so that an additional
	 * xmlDocFree call is required to free all memory. */
	doc = xmlTextReaderCurrentDoc(reader);

	while (true) { /* BEAM: loop doesn't iterate - Because get_next_tag() macro uses "break", at most once loop is needed here. */
		get_next_tag();
		if (! strcmp(name, "extentinfo")) {
			ret = _xml_parse_extents(reader, IDX_VERSION_SPARSE, d);
			if (ret < 0) {
				/* XML parser: failed to read extent list from file (%d) */
				ltfsmsg(ALX0069E, ret);
			}
		}
		break;
	}

	if (doc)
		xmlFreeDoc(doc);
	xmlFreeTextReader(reader);

	return ret;
}

/**************************************************************************************
 * Global Functions
 **************************************************************************************/

int xml_label_from_file(const char *filename, struct ltfs_label *label)
{
	int ret;
	xmlTextReaderPtr reader;

	CHECK_ARG_NULL(filename, -LTFS_NULL_ARG);
	CHECK_ARG_NULL(label, -LTFS_NULL_ARG);

	reader = xmlReaderForFile(filename, NULL, XML_PARSE_NOERROR | XML_PARSE_NOWARNING);
	if (! reader) {
		ltfsmsg(ALX0014E, filename);
		return -1;
	}

	ret = _xml_parse_label(reader, label);
	if (ret < 0)
		ltfsmsg(ALX0015E, filename);
	xmlFreeTextReader(reader);

	return ret;
}

int xml_label_from_mem(const char *buf, int buf_size, struct ltfs_label *label)
{
	int ret;
	xmlTextReaderPtr reader;

	CHECK_ARG_NULL(buf, -LTFS_NULL_ARG);
	CHECK_ARG_NULL(label, -LTFS_NULL_ARG);

	reader = xmlReaderForMemory(buf, buf_size, NULL, NULL, XML_PARSE_NOERROR | XML_PARSE_NOWARNING);
	if (! reader) {
		ltfsmsg(ALX0016E);
		return -LTFS_LIBXML2_FAILURE;
	}

	ret = _xml_parse_label(reader, label);
	if (ret < 0) {
		/* TODO: Update the message */
		ltfsmsg(ALX0017E, ret);
		ret = -LTFS_LABEL_INVALID;
	}
	xmlFreeTextReader(reader);

	return ret;
}

/**
 * Parse an XML schema file and populate the priv->root virtual dentry tree
 * with the nodes found during the scanning.
 * @param filename XML input file.
 * @param idx LTFS index.
 * @param vol LTFS volume to which the index belongs. Can be NULL.
 * @return 0 on success or a negative value on error.
 */
int xml_schema_from_file(const char *filename, struct ltfs_index *idx, struct ltfs_volume *vol)
{
	int ret;
	xmlTextReaderPtr reader;
	xmlDocPtr doc;

	CHECK_ARG_NULL(filename, -LTFS_NULL_ARG);
	CHECK_ARG_NULL(idx, -LTFS_NULL_ARG);

	reader = xmlReaderForFile(filename, NULL, XML_PARSE_NOERROR | XML_PARSE_NOWARNING | XML_PARSE_HUGE);
	if (! reader) {
		ltfsmsg(ALX0018E, filename);
		return -LTFS_FILE_ERR;
	}

	/* Workaround for old libxml2 version on OS X 10.5: the method used to preserve
	 * unknown tags modifies the behavior of xmlFreeTextReader so that an additional
	 * xmlDocFree call is required to free all memory. */
	doc = xmlTextReaderCurrentDoc(reader);
	ret = _xml_parse_schema(reader, false, idx, vol);
	if (ret < 0)
		ltfsmsg(ALX0019E, filename, ret);
	if (doc)
		xmlFreeDoc(doc);
	xmlFreeTextReader(reader);

#ifdef DEBUG
	/* dump the tree if it isn't too large */
	if (ret == 0 && idx->file_count < 1000)
		fs_dump_tree(idx->root);
#endif

	return ret;
}

/**
 * Parse an Index from tape and populate the vol->index->root virtual dentry tree
 * with the nodes found during the scanning.
 * If a file mark is encountered at the end of the Index, the tape is positioned before
 * the file mark.
 * @param eod_pos EOD block position for the current partition, or 0 to assume EOD will not be
 *                encountered during parsing.
 * @param skip_dir skip parsing directory
 * @param vol LTFS volume.
 * @return 0 on success, LTFS_NO_TRAIL_FM if parsing succeeded but no file mark was encountered,
 *         or a negative value on error.
 */
int xml_schema_from_tape(uint64_t eod_pos, bool skip_dir, struct ltfs_volume *vol)
{
	int ret, bk = -1;
	struct tc_position current_pos;
	struct xml_input_tape *ctx;
	xmlParserInputBufferPtr read_buf;
	xmlTextReaderPtr reader;
	xmlDocPtr doc;

	CHECK_ARG_NULL(vol, -LTFS_NULL_ARG);

	ret = tape_get_position(vol->device, &current_pos);
	if (ret < 0) {
		ltfsmsg(ALX0020E, ret);
		return ret;
	}

	/* Create output callback context data structure. */
	ctx = malloc(sizeof(struct xml_input_tape));
	if (! ctx) {
		ltfsmsg(ALC0002E, "xml_schema_from_tape: ctx");
		return -LTFS_NO_MEMORY;
	}
	ctx->buf = malloc(vol->label->blocksize + LTFS_CRC_SIZE);
	if (! ctx->buf) {
		ltfsmsg(ALC0002E, "xml_schema_from_tape: ctx->buf");
		free(ctx);
		return -LTFS_NO_MEMORY;
	}

	ctx->fd              = -1;
	ctx->errno_fd        = 0;
	if (vol->index_cache_path_r)
		xml_acquire_file_lock(vol->index_cache_path_r, &ctx->fd, &bk, true);

	ctx->vol             = vol;
	ctx->err_code        = 0;
	ctx->current_pos     = current_pos.block;
	ctx->eod_pos         = eod_pos;
	ctx->saw_small_block = false;
	ctx->saw_file_mark   = false;
	ctx->buf_size        = vol->label->blocksize;
	ctx->buf_start       = 0;
	ctx->buf_used        = 0;

	/* Create input buffer pointer. */
	read_buf = xmlParserInputBufferCreateIO(xml_input_tape_read_callback,
											xml_input_tape_close_callback,
											ctx, XML_CHAR_ENCODING_NONE);
	if (! read_buf) {
		ltfsmsg(ALX0021E);
		if (ctx->fd >= 0)
			xml_release_file_lock(vol->index_cache_path_r, ctx->fd, bk, false);
		free(ctx->buf);
		free(ctx);
		return -LTFS_LIBXML2_FAILURE;
	}

	/* Create XML reader. */
	reader = xmlNewTextReader(read_buf, NULL);
	if (! reader) {
		ltfsmsg(ALX0022E);
		xmlFreeParserInputBuffer(read_buf);
		if (ctx->fd >= 0)
			xml_release_file_lock(vol->index_cache_path_r, ctx->fd, bk, false);
		free(ctx->buf);
		free(ctx);
		return -LTFS_LIBXML2_FAILURE;
	}

#if HAVE_XML_READER_SETUP
	/* Set XML text reader options if it is possible (may be libxml2 2.7 or later) */
	ret = xmlTextReaderSetup(reader, NULL, NULL, NULL, XML_PARSE_NOERROR | XML_PARSE_NOWARNING | XML_PARSE_HUGE);
	if (ret < 0) {
		ltfsmsg(ALX0022E);
		xmlFreeTextReader(reader);
		xmlFreeParserInputBuffer(read_buf);
		if (ctx->fd >= 0)
			xml_release_file_lock(vol->index_cache_path_r, ctx->fd, bk, false);
		free(ctx->buf);
		free(ctx);
		return -LTFS_LIBXML2_FAILURE;
	}
#endif

	/* The blocks read while searching for an index are not all XML (data
	 * blocks sit between the indexes). XML_PARSE_NOERROR keeps libxml2
	 * quiet about them up to 2.13; from 2.15 the reader reports through
	 * its error handler regardless, so install a silent one. altfs logs
	 * the failure itself (ALX0023E / ALB0084W). */
	xmlTextReaderSetErrorHandler(reader, _xml_reader_quiet, NULL);

	/* Workaround for old libxml2 version on OS X 10.5. See comment in xml_schema_from_file()
	 * for details. */
	doc = xmlTextReaderCurrentDoc(reader);

	/* Generate the Index. */
	ret = _xml_parse_schema(reader, skip_dir, vol->index, vol);
	if (ctx->err_code < 0) {
		/* Error happens while reading tape */
		ltfsmsg(ALX0113E, ctx->err_code);
		ret = ctx->err_code;
	}
	if (ret < 0) {
		ltfsmsg(ALX0023E, ret);
		if (ret == -1) {
			/* Unexpected error code, we need to investigate */
			ltfsmsg(ALX0114W, ret);
			ret = -LTFS_INDEX_INVALID;
		}
	} else if (ret == 0) {
		if(!ctx->saw_file_mark) {
			/* Return positive value intentionally, for recovering later */
			ret = LTFS_NO_TRAIL_FM;
		}
	}

	if (doc)
		xmlFreeDoc(doc);
	xmlFreeTextReader(reader);
	xmlFreeParserInputBuffer(read_buf);

	if (ctx->fd >= 0)
		xml_release_file_lock(vol->index_cache_path_r, ctx->fd, bk, false);

	free(ctx->buf);
	free(ctx);

#ifdef DEBUG
	/* dump the tree if it isn't too large */
	if (ret >= 0 && vol->index->file_count < 1000)
		fs_dump_tree(vol->index->root);
#endif

	return ret;
}

/**
 * Parse an XML file for dcache and reconstruct dentry
 * @param filename file name for dentry.
 * @param dentry dentry to reconstruct
 * @return 0 on success or a negative value on error.
 */
int xml_extent_symlink_info_from_file(const char *filename, struct dentry *d)
{
	int ret;

	CHECK_ARG_NULL(filename, -LTFS_NULL_ARG);
	CHECK_ARG_NULL(d, -LTFS_NULL_ARG);

	ret = _xml_extentlist_from_file(filename, d);

	if (d->realsize==0) {
		ret = _xml_symlinkinfo_from_file(filename, d);
	}

	return ret;
}

/**
 * Parse incremental index entry (file or directory)
 * @param reader XML text reader
 * @param entry Output entry structure
 * @param vol LTFS volume
 * @return 0 on success or a negative value on error
 */
static int _xml_parse_incindex_entry(xmlTextReaderPtr reader,
									 struct incindex_entry *entry,
									 struct ltfs_volume *vol)
{
	xmlChar *name, *value;
	int ret = 0;
	int type;

	CHECK_ARG_NULL(reader, -LTFS_NULL_ARG);
	CHECK_ARG_NULL(entry, -LTFS_NULL_ARG);

	memset(entry, 0, sizeof(struct incindex_entry));

	name = xmlTextReaderName(reader);
	if (!name) {
		ltfsmsg(ALX0030E, "NULL");
		return -LTFS_INDEX_INVALID;
	}

	/* Determine if this is a directory or file */
	if (xmlStrcmp(name, BAD_CAST "directory") == 0) {
		entry->is_directory = true;
	} else if (xmlStrcmp(name, BAD_CAST "file") == 0) {
		entry->is_directory = false;
	} else {
		ltfsmsg(ALX0031E, (char *)name);
		xmlFree(name);
		return -LTFS_INDEX_INVALID;
	}
	xmlFree(name);

	/* Parse child elements */
	while ((ret = xmlTextReaderRead(reader)) == 1) {
		type = xmlTextReaderNodeType(reader);
		name = xmlTextReaderName(reader);

		if (type == XML_READER_TYPE_ELEMENT) {
			if (xmlStrcmp(name, BAD_CAST "name") == 0) {
				value = xmlTextReaderReadString(reader);
				if (value) {
					ret = decode_entry_name(&entry->name, (char *)value);
					xmlFree(value);
					if (ret < 0) {
						xmlFree(name);
						return ret;
					}
				}
			} else if (xmlStrcmp(name, BAD_CAST "fileuid") == 0) {
				value = xmlTextReaderReadString(reader);
				if (value) {
					entry->uid = strtoull((char *)value, NULL, 10);
					xmlFree(value);
				}
			} else if (xmlStrcmp(name, BAD_CAST "modifytime") == 0) {
				value = xmlTextReaderReadString(reader);
				if (value) {
					ret = xml_parse_time(true, (char *)value, &entry->modify_time);
					xmlFree(value);
					if (ret < 0) {
						xmlFree(name);
						return ret;
					}
				}
			} else if (xmlStrcmp(name, BAD_CAST "deleted") == 0) {
				entry->is_deleted = true;
			} else if (xmlStrcmp(name, BAD_CAST "contents") == 0) {
				/* Skip contents for now - handled at higher level */
				xmlTextReaderNext(reader);
			}
		} else if (type == XML_READER_TYPE_END_ELEMENT) {
			name = xmlTextReaderName(reader);
			if (xmlStrcmp(name, BAD_CAST "directory") == 0 ||
				xmlStrcmp(name, BAD_CAST "file") == 0) {
				xmlFree(name);
				break;
			}
		}

		xmlFree(name);
	}

	if (ret < 0) {
		if (entry->name) {
			free(entry->name);
			entry->name = NULL;
		}
		return ret;
	}

	return 0;
}

/**
 * Free incremental index entries
 * @param entries Array of entries
 * @param entry_count Number of entries
 */
void xml_free_incindex_entries(struct incindex_entry *entries, int entry_count)
{
	int i;

	if (!entries)
		return;

	for (i = 0; i < entry_count; i++) {
		if (entries[i].name) {
			free(entries[i].name);
			entries[i].name = NULL;
		}
	}
}

/**
 * Free a single incremental index entry
 * @param entry Entry to free
 */
void xml_free_incindex_entry(struct incindex_entry *entry)
{
	if (!entry)
		return;

	if (entry->name) {
		free(entry->name);
		entry->name = NULL;
	}
}

/**
 * Parse incremental index contents section with streaming callback
 * @param reader XML text reader
 * @param callback Function to call for each parsed entry
 * @param user_data User data to pass to callback
 * @param entry_count Pointer to current entry count
 * @param vol LTFS_volume
 * @return 0 on success or a negative value on error
 */
int _xml_parse_incindex_contents(xmlTextReaderPtr reader,
								  incindex_entry_callback_t callback,
								  void *user_data,
								  int *entry_count,
								  struct ltfs_volume *vol)
{
	xmlChar *name;
	int ret = 0;
	int type;
	struct incindex_entry entry;

	CHECK_ARG_NULL(reader, -LTFS_NULL_ARG);
	CHECK_ARG_NULL(callback, -LTFS_NULL_ARG);
	CHECK_ARG_NULL(entry_count, -LTFS_NULL_ARG);

	while ((ret = xmlTextReaderRead(reader)) == 1) {
		type = xmlTextReaderNodeType(reader);
		name = xmlTextReaderName(reader);

		if (type == XML_READER_TYPE_ELEMENT) {
			if (xmlStrcmp(name, BAD_CAST "directory") == 0 ||
				xmlStrcmp(name, BAD_CAST "file") == 0) {

				/* Parse single entry */
				ret = _xml_parse_incindex_entry(reader, &entry, vol);
				if (ret < 0) {
					xmlFree(name);
					return ret;
				}

				/* Call callback with parsed entry */
				ret = callback(&entry, user_data);

				/* Free entry memory */
				xml_free_incindex_entry(&entry);

				/* Check callback result */
				if (ret < 0) {
					xmlFree(name);
					return ret;
				}

				(*entry_count)++;
			}
		} else if (type == XML_READER_TYPE_END_ELEMENT) {
			if (xmlStrcmp(name, BAD_CAST "contents") == 0) {
				xmlFree(name);
				break;
			}
		}

		xmlFree(name);
	}

	return ret < 0 ? ret : 0;
}

/* Forward declaration for recursive use */
static int _xml_apply_incindex_contents(xmlTextReaderPtr reader, struct dentry *parent,
										int *count, struct ltfs_volume *vol);

/**
 * Drop all extended attributes of a dentry.
 */
static void _xml_clear_dentry_xattrs(struct dentry *d)
{
	struct xattr_info *xattr, *xattr_aux;

	TAILQ_FOREACH_SAFE(xattr, &d->xattrlist, list, xattr_aux) {
		TAILQ_REMOVE(&d->xattrlist, xattr, list);
		free(xattr->key.name);
		if (xattr->value)
			free(xattr->value);
		free(xattr);
	}
}

/**
 * Take a child out of a directory and release it.
 */
static void _xml_unlink_incindex_child(struct dentry *parent, struct dentry *d, struct ltfs_volume *vol)
{
	struct name_list *nl;
	int rc = 0;

	acquirewrite_mrsw(&parent->contents_lock);
	nl = fs_find_key_from_hash_table(parent->child_list, d->platform_safe_name, &rc);
	if (nl) {
		HASH_DEL(parent->child_list, nl);
		free(nl->name);
		free(nl);
	}
	releasewrite_mrsw(&parent->contents_lock);
	d->parent = NULL;
	if (!d->isdir) {
		--vol->index->file_count;
		/* The caller holds vol->lock for write */
		ltfs_update_valid_block_count_unlocked(vol, -1 * (int64_t)d->used_blocks);
	}
	/* Release the "in tree" reference (numhandles: 1→0 → freed) */
	fs_release_dentry(d);
}

/**
 * Dispose a file dentry that _xml_parse_file() allocated but that never made it into the tree.
 */
static void _xml_dispose_incindex_file(struct dentry *file, struct ltfs_volume *vol)
{
	file->parent = NULL;
	--vol->index->file_count;
	fs_release_dentry(file);
}

/**
 * Apply one file entry from the incremental index to the dentry tree.
 * A file entry that is not a deletion record is a complete file element, the same one a full
 * index holds. It is parsed by the parser of the full index, so that everything a file can
 * carry (extended attributes, read-only flag, symlink target, preserved tags, ...) is
 * recovered, and the new dentry replaces the one of the last full index.
 * On entry, reader is positioned AT the <file> start element.
 * On return, reader is positioned AT the </file> end element.
 */
static int _xml_apply_incindex_file(xmlTextReaderPtr reader, struct dentry *parent,
									int *count, struct ltfs_volume *vol)
{
	struct name_list *entry, *nl;
	struct dentry *file, *old = NULL;
	bool deleted = false;
	int ret, rc = 0;

	/* <file/> has no end tag, the parser would take the following entries for its children */
	if (xmlTextReaderIsEmptyElement(reader) != 0) {
		ltfsmsg(ALX0011E, "file");
		return -LTFS_XML_EMPTY;
	}

	entry = calloc(1, sizeof(struct name_list));
	if (!entry) {
		ltfsmsg(ALC0002E, "_xml_apply_incindex_file");
		return -LTFS_NO_MEMORY;
	}

	ret = _xml_parse_file(reader, vol->index, parent, entry, &deleted);
	file = entry->d;
	if (ret < 0 || !file || !file->name.name) {
		/* _xml_parse_file() hands the dentry out through the entry once it has a name */
		if (file)
			_xml_dispose_incindex_file(file, vol);
		free(entry);
		if (ret >= 0) {
			ltfsmsg(ALX0120E, "(no name)");
			ret = -LTFS_INDEX_INVALID;
		}
		return ret;
	}

	nl = fs_find_key_from_hash_table(parent->child_list, file->name.name, &rc);
	if (rc != 0) {
		ltfsmsg(ALF0031E, "_xml_apply_incindex_file", rc);
		_xml_dispose_incindex_file(file, vol);
		free(entry);
		return -LTFS_INDEX_INVALID;
	}
	if (nl)
		old = nl->d;

	if (deleted) {
		if (old) {
			if (old->isdir) {
				ltfsmsg(ALX0121E, file->name.name);
				ret = -LTFS_INDEX_INVALID;
			} else {
				_xml_unlink_incindex_child(parent, old, vol);
				ltfsmsg(ALX0006I, file->name.name);
			}
		} else
			ltfsmsg(ALX0005I, file->name.name);

		/* Dispose the dentry that only carried the name */
		free(entry);
		_xml_dispose_incindex_file(file, vol);

		if (ret < 0)
			return ret;
		(*count)++;
		return 0;
	}

	/* An existing object of the same name must be the same object */
	if (old && (old->isdir || old->uid != file->uid)) {
		ltfsmsg(ALX0121E, file->name.name);
		_xml_dispose_incindex_file(file, vol);
		free(entry);
		return -LTFS_INDEX_INVALID;
	}

	if (old) {
		_xml_unlink_incindex_child(parent, old, vol);
		ltfsmsg(ALX0004I, file->name.name);
	} else
		ltfsmsg(ALX0003I, file->name.name);

	/* Put the new dentry into the directory, fs_update_platform_safe_names() owns the entry */
	{
		struct name_list *list = NULL;
		HASH_ADD_KEYPTR(hh, list, entry->name, strlen(entry->name), entry);
		ret = fs_update_platform_safe_names(parent, vol->index, list);
		if (ret < 0)
			return ret;
	}

	file->dirty = true;
	(*count)++;
	return 0;
}

/**
 * Apply one directory entry from the incremental index to the dentry tree.
 * A directory entry is a deletion record, a directory that is modified itself, the path to
 * changed children (its contents are incremental entries again), or a new directory with all
 * of its contents. Its fields are optional, unlike the ones of a full index.
 * Files are handled by _xml_apply_incindex_file().
 * On entry, reader is positioned AT the <directory> start element.
 * On return, reader is positioned after the </directory> end element.
 */
static int _xml_apply_incindex_dir(xmlTextReaderPtr reader, struct dentry *parent,
								   int *count, struct ltfs_volume *vol)
{
	xmlChar *tag_name_mem, *name, *val;
	const bool is_dir = true;
	char *entry_name = NULL;
	uint64_t uid = 0;
	bool is_deleted = false;
	struct ltfs_timespec ctime = {0}, mtime = {0}, atime = {0}, chtime = {0}, btime = {0};
	struct dentry *d = NULL;
	struct name_list *nl;
	bool d_existing = false;  /* true if dentry already existed (MODIFY), false if created (CREATE) */
	bool has_readonly = false, readonly = false;
	int ret = 0, type, rc = 0;

	/* Only a directory element is handled here */
	tag_name_mem = xmlTextReaderName(reader);
	if (!tag_name_mem)
		return -LTFS_LIBXML2_FAILURE;
	if (xmlStrcmp(tag_name_mem, BAD_CAST "directory") != 0) {
		xmlFree(tag_name_mem);
		return -LTFS_INDEX_INVALID;
	}
	xmlFree(tag_name_mem);

	/* Stream through child elements */
	while ((ret = xmlTextReaderRead(reader)) == 1) {
		type = xmlTextReaderNodeType(reader);
		name = xmlTextReaderName(reader);
		if (!name)
			continue;

		if (type == XML_READER_TYPE_ELEMENT) {
			if (xmlStrcmp(name, BAD_CAST "name") == 0) {
				val = xmlTextReaderReadString(reader);
				if (val) {
					ret = decode_entry_name(&entry_name, (char *)val);
					xmlFree(val);
					if (ret < 0) { xmlFree(name); goto out; }
				}
			} else if (xmlStrcmp(name, BAD_CAST "deleted") == 0) {
				is_deleted = true;
			} else if (xmlStrcmp(name, BAD_CAST "readonly") == 0) {
				val = xmlTextReaderReadString(reader);
				if (val) {
					ret = xml_parse_bool(&readonly, (char *)val);
					xmlFree(val);
					if (ret < 0) {
						ltfsmsg(ALX0110E, "readonly", entry_name ? entry_name : "(no name)");
						ret = -LTFS_XML_WRONG_RO_DIR;
						xmlFree(name);
						goto out;
					}
					has_readonly = true;
				}
			} else if (xmlStrcmp(name, BAD_CAST "extendedattributes") == 0) {
				/* The list in the incremental index replaces the one of the full index */
				if (!d && !is_deleted && entry_name) {
					nl = fs_find_key_from_hash_table(parent->child_list, entry_name, &rc);
					if (nl) {
						d = nl->d;
						d_existing = true;
					} else {
						d = fs_allocate_dentry(parent, entry_name, NULL, is_dir,
											   false, false, vol->index);
						if (!d) { ret = -LTFS_NO_MEMORY; xmlFree(name); goto out; }
					}
				}
				if (d) {
					_xml_clear_dentry_xattrs(d);
					if (xmlTextReaderIsEmptyElement(reader) == 0) {
						ret = _xml_parse_xattrs(reader, d);
						if (ret < 0) { xmlFree(name); goto out; }
					}
				} else {
					if (xml_skip_tag(reader) < 0) { xmlFree(name); ret = -LTFS_XML_SKIP_FAIL; goto out; }
				}
			} else if (xmlStrcmp(name, BAD_CAST UID_TAGNAME) == 0) {
				val = xmlTextReaderReadString(reader);
				if (val) { uid = strtoull((char *)val, NULL, 10); xmlFree(val); }
			} else if (xmlStrcmp(name, BAD_CAST "creationtime") == 0) {
				val = xmlTextReaderReadString(reader);
				if (val) { xml_parse_time(true, (char *)val, &ctime); xmlFree(val); }
			} else if (xmlStrcmp(name, BAD_CAST "changetime") == 0) {
				val = xmlTextReaderReadString(reader);
				if (val) { xml_parse_time(true, (char *)val, &chtime); xmlFree(val); }
			} else if (xmlStrcmp(name, BAD_CAST "modifytime") == 0) {
				val = xmlTextReaderReadString(reader);
				if (val) { xml_parse_time(true, (char *)val, &mtime); xmlFree(val); }
			} else if (xmlStrcmp(name, BAD_CAST "accesstime") == 0) {
				val = xmlTextReaderReadString(reader);
				if (val) { xml_parse_time(true, (char *)val, &atime); xmlFree(val); }
			} else if (xmlStrcmp(name, BAD_CAST BACKUPTIME_TAGNAME) == 0) {
				val = xmlTextReaderReadString(reader);
				if (val) { xml_parse_time(true, (char *)val, &btime); xmlFree(val); }
			} else if (xmlStrcmp(name, BAD_CAST "contents") == 0) {
				/* Find or create directory dentry before recursing */
				if (!d && !is_deleted && entry_name) {
					nl = fs_find_key_from_hash_table(parent->child_list, entry_name, &rc);
					if (nl) {
						d = nl->d;
						d_existing = true;
					} else {
						d = fs_allocate_dentry(parent, entry_name, NULL, is_dir,
											   false, false, vol->index);
						if (!d) { ret = -LTFS_NO_MEMORY; xmlFree(name); goto out; }
					}
				}
				if (d) {
					/* <contents/> of an empty directory has no end tag to read up to */
					ret = xmlTextReaderIsEmptyElement(reader);
					if (ret < 0) {
						ltfsmsg(ALX0010E);
						ret = -LTFS_XML_EMPTY_UNKNOWN;
					} else if (ret == 0)
						ret = _xml_apply_incindex_contents(reader, d, count, vol);
					if (ret < 0) { xmlFree(name); goto out; }
				} else {
					/* No dentry (deleted dir with contents?) - skip */
					if (xml_skip_tag(reader) < 0) { xmlFree(name); ret = -LTFS_XML_SKIP_FAIL; goto out; }
				}
			} else {
				/* Skip unrecognized or unneeded tags (readonly, etc.) */
				if (xml_skip_tag(reader) < 0) { xmlFree(name); ret = -LTFS_XML_SKIP_FAIL; goto out; }
			}
		} else if (type == XML_READER_TYPE_END_ELEMENT) {
			if (xmlStrcmp(name, BAD_CAST "directory") == 0 ||
				xmlStrcmp(name, BAD_CAST "file") == 0) {
				xmlFree(name);

				/* Every entry has a name, and every entry that is not a deletion has a UID */
				if (!entry_name || (!is_deleted && !uid)) {
					ltfsmsg(ALX0120E, entry_name ? entry_name : "(no name)");
					ret = -LTFS_INDEX_INVALID;
					goto out;
				}

				/* Apply the operation */
				if (is_deleted) {
					/* Find dentry and delete it from parent */
					if (entry_name) {
						nl = fs_find_key_from_hash_table(parent->child_list, entry_name, &rc);
						if (nl) {
							d = nl->d;
							/* Remove from parent hash table */
							acquirewrite_mrsw(&parent->contents_lock);
							nl = fs_find_key_from_hash_table(parent->child_list,
															 d->platform_safe_name, &rc);
							if (nl) {
								HASH_DEL(parent->child_list, nl);
								free(nl->name);
								free(nl);
							}
							releasewrite_mrsw(&parent->contents_lock);
							d->parent = NULL;
							if (!d->isdir)
								--vol->index->file_count;
							/* Release the "in tree" reference (numhandles: 1→0 → freed) */
							fs_release_dentry(d);
							d = NULL;
							ltfsmsg(ALX0006I, entry_name);
						} else {
							ltfsmsg(ALX0005I, entry_name);
						}
					}
				} else {
					/* Find or create dentry if not done yet (no extentinfo or contents) */
					if (!d && entry_name) {
						nl = fs_find_key_from_hash_table(parent->child_list, entry_name, &rc);
						if (nl) {
							d = nl->d;
							d_existing = true;
						} else {
							d = fs_allocate_dentry(parent, entry_name, NULL, is_dir,
														   false, false, vol->index);
							if (!d) { ret = -LTFS_NO_MEMORY; goto out; }
						}
					}

					/* An existing object of the same name must be the same object */
					if (d && d_existing && (d->uid != uid || d->isdir != is_dir)) {
						ltfsmsg(ALX0121E, entry_name);
						ret = -LTFS_INDEX_INVALID;
						goto out;
					}

					/* Apply metadata to dentry */
					if (d) {
						if (uid) {
							d->uid = uid;
							if (uid > vol->index->uid_number)
								vol->index->uid_number = uid;
						}
						if (has_readonly)
							d->readonly = readonly;
						if (ctime.tv_sec || ctime.tv_nsec)
							d->creation_time = ctime;
						if (chtime.tv_sec || chtime.tv_nsec)
							d->change_time = chtime;
						if (mtime.tv_sec || mtime.tv_nsec)
							d->modify_time = mtime;
						if (atime.tv_sec || atime.tv_nsec)
							d->access_time = atime;
						if (btime.tv_sec || btime.tv_nsec)
							d->backup_time = btime;
						d->dirty = true;
						if (d_existing)
							ltfsmsg(ALX0004I, entry_name);
						else
							ltfsmsg(ALX0003I, entry_name);
					}
				}

				(*count)++;
				ret = 0;
				goto out;
			}
		}

		xmlFree(name);
	}

out:
	if (entry_name)
		free(entry_name);
	return ret;
}

/**
 * Apply all entries in a <contents> section of the incremental index.
 * On entry, reader is positioned AT the <contents> start element.
 * On return, reader is positioned after the </contents> end element.
 */
static int _xml_apply_incindex_contents(xmlTextReaderPtr reader, struct dentry *parent,
										int *count, struct ltfs_volume *vol)
{
	xmlChar *name;
	int ret = 0, type;

	while ((ret = xmlTextReaderRead(reader)) == 1) {
		type = xmlTextReaderNodeType(reader);
		name = xmlTextReaderName(reader);
		if (!name)
			continue;

		if (type == XML_READER_TYPE_ELEMENT) {
			if (xmlStrcmp(name, BAD_CAST "file") == 0) {
				xmlFree(name);
				ret = _xml_apply_incindex_file(reader, parent, count, vol);
				if (ret < 0)
					return ret;
				continue;
			}

			if (xmlStrcmp(name, BAD_CAST "directory") == 0) {
				xmlFree(name);
				ret = _xml_apply_incindex_dir(reader, parent, count, vol);
				if (ret < 0)
					return ret;
				continue;
			}

			/* Only files and directories can live in a contents tag */
			ltfsmsg(ALX0119E, (char *)name);
			xmlFree(name);
			return -LTFS_INDEX_INVALID;
		} else if (type == XML_READER_TYPE_END_ELEMENT) {
			if (xmlStrcmp(name, BAD_CAST "contents") == 0) {
				xmlFree(name);
				break;
			}
		}

		xmlFree(name);
	}

	return ret < 0 ? ret : 0;
}

/**
 * Apply a field of the root directory. The root is no entry of the incremental journal, an
 * incremental index opens with it and carries its read-only flag, time stamps and extended
 * attributes when it is modified. Its name is the volume name and is not applied here.
 * On entry, reader is positioned AT the start element of the field.
 */
static int _xml_apply_incindex_root_field(xmlTextReaderPtr reader, const xmlChar *name,
										  struct dentry *root)
{
	struct ltfs_timespec *ts = NULL;
	xmlChar *val;
	int ret = 0;

	if (xmlStrcmp(name, BAD_CAST "extendedattributes") == 0) {
		/* The list in the incremental index replaces the one of the full index */
		_xml_clear_dentry_xattrs(root);
		if (xmlTextReaderIsEmptyElement(reader) == 0)
			ret = _xml_parse_xattrs(reader, root);
		return ret;
	}

	if (xmlStrcmp(name, BAD_CAST "creationtime") == 0)
		ts = &root->creation_time;
	else if (xmlStrcmp(name, BAD_CAST "changetime") == 0)
		ts = &root->change_time;
	else if (xmlStrcmp(name, BAD_CAST "modifytime") == 0)
		ts = &root->modify_time;
	else if (xmlStrcmp(name, BAD_CAST "accesstime") == 0)
		ts = &root->access_time;
	else if (xmlStrcmp(name, BAD_CAST BACKUPTIME_TAGNAME) == 0)
		ts = &root->backup_time;
	else if (xmlStrcmp(name, BAD_CAST "readonly") != 0)
		return 0; /* name, fileuid */

	val = xmlTextReaderReadString(reader);
	if (!val)
		return 0;

	if (ts)
		ret = xml_parse_time(true, (char *)val, ts);
	else
		ret = xml_parse_bool(&root->readonly, (char *)val);
	xmlFree(val);

	if (ret < 0) {
		ltfsmsg(ALX0110E, (char *)name, "/");
		return -LTFS_INDEX_INVALID;
	}

	return 0;
}

/**
 * Read and apply an incremental index directly from tape, performing full recursive
 * tree manipulation (handles extents, nested directories, all timestamps).
 * Caller must hold vol->lock (write) before calling.
 *
 * @param eod_pos End-of-data position on the current partition
 * @param entry_count Output: number of entries applied
 * @param vol LTFS volume with in-memory index already loaded
 * @return 0 on success (with trailing FM), LTFS_NO_TRAIL_FM if no FM, negative on error.
 *         Returns -LTFS_INDEX_INVALID if the current tape position does not hold an inc index.
 */
int xml_apply_incindex_from_tape(uint64_t eod_pos, int *entry_count, struct ltfs_volume *vol)
{
	int ret, bk = -1;
	struct tc_position current_pos;
	struct xml_input_tape *ctx;
	xmlParserInputBufferPtr read_buf;
	xmlTextReaderPtr reader;
	xmlChar *name;
	int type;
	int count = 0;

	CHECK_ARG_NULL(entry_count, -LTFS_NULL_ARG);
	CHECK_ARG_NULL(vol, -LTFS_NULL_ARG);

	*entry_count = 0;

	/* Save current position */
	ret = tape_get_position(vol->device, &current_pos);
	if (ret < 0) {
		ltfsmsg(ALX0020E, ret);
		return ret;
	}

	/* Allocate XML input context */
	ctx = calloc(1, sizeof(struct xml_input_tape));
	if (!ctx) {
		ltfsmsg(ALC0002E, "xml_apply_incindex_from_tape: ctx");
		return -LTFS_NO_MEMORY;
	}

	ctx->vol = vol;
	ctx->current_pos = current_pos.block;
	ctx->eod_pos = eod_pos;
	ctx->buf_size = vol->label->blocksize;
	ctx->buf = malloc(ctx->buf_size);
	if (!ctx->buf) {
		ltfsmsg(ALC0002E, "xml_apply_incindex_from_tape: buffer");
		free(ctx);
		return -LTFS_NO_MEMORY;
	}

	/* Try to get index cache */
	ctx->fd = -1;
	if (vol->index_cache_path_r) {
		ret = xml_acquire_file_lock(vol->index_cache_path_r, &ctx->fd, &bk, false);
		if (ret < 0 || ctx->fd < 0)
			ctx->fd = -1;
	}

	/* Create XML reader */
	read_buf = xmlParserInputBufferCreateIO(xml_input_tape_read_callback,
											xml_input_tape_close_callback,
											ctx, XML_CHAR_ENCODING_NONE);
	if (!read_buf) {
		ltfsmsg(ALX0021E);
		ret = -LTFS_LIBXML2_FAILURE;
		goto out_free_ctx;
	}

	reader = xmlNewTextReader(read_buf, NULL);
	if (!reader) {
		ltfsmsg(ALX0022E);
		ret = -LTFS_LIBXML2_FAILURE;
		goto out_free_buf;
	}

	/* Find <ltfsincrementalindex> root tag */
	ret = xmlTextReaderRead(reader);
	while (ret == 1 && xmlTextReaderNodeType(reader) != XML_READER_TYPE_ELEMENT)
		ret = xmlTextReaderRead(reader);

	if (ret < 0) {
		ltfsmsg(ALX0023E, ret);
		ret = -LTFS_LIBXML2_FAILURE;
		goto out_free_reader;
	}

	name = xmlTextReaderName(reader);
	if (!name || xmlStrcmp(name, BAD_CAST "ltfsincrementalindex") != 0) {
		if (name) { ltfsmsg(ALX0024E, (char *)name); xmlFree(name); }
		else       { ltfsmsg(ALX0024E, "NULL"); }
		ret = -LTFS_INDEX_INVALID;
		goto out_free_reader;
	}
	xmlFree(name);

	/* Scan top-level elements: update uid_number from <highestfileuid>,
	 * then descend into the root <directory>'s <contents>. */
	while ((ret = xmlTextReaderRead(reader)) == 1) {
		type = xmlTextReaderNodeType(reader);
		name = xmlTextReaderName(reader);
		if (!name)
			continue;

		if (type == XML_READER_TYPE_ELEMENT) {
			if (xmlStrcmp(name, BAD_CAST NEXTUID_TAGNAME) == 0) {
				xmlChar *val = xmlTextReaderReadString(reader);
				if (val) {
					unsigned long long uid_num = strtoull((char *)val, NULL, 10);
					xmlFree(val);
					if (uid_num > vol->index->uid_number)
						vol->index->uid_number = uid_num;
				}
			} else if (xmlStrcmp(name, BAD_CAST "directory") == 0) {
				/* Found the root directory entry — scan for its <contents> */
				xmlFree(name);
				while ((ret = xmlTextReaderRead(reader)) == 1) {
					type = xmlTextReaderNodeType(reader);
					name = xmlTextReaderName(reader);
					if (!name) continue;
					if (type == XML_READER_TYPE_ELEMENT &&
						xmlStrcmp(name, BAD_CAST "contents") == 0) {
						xmlFree(name);
						/* <contents/>: nothing to apply, same result as an applied list */
						ret = xmlTextReaderIsEmptyElement(reader);
						if (ret < 0) {
							ltfsmsg(ALX0010E);
							ret = -LTFS_XML_EMPTY_UNKNOWN;
						} else if (ret == 0)
							ret = _xml_apply_incindex_contents(reader,
															   vol->index->root,
															   &count, vol);
						else
							ret = 0;
						goto done_scanning;
					}
					if (type == XML_READER_TYPE_ELEMENT) {
						/* Fields of the root directory, written when it is dirty */
						ret = _xml_apply_incindex_root_field(reader, name, vol->index->root);
						if (ret < 0) {
							xmlFree(name);
							goto done_scanning;
						}
					}
					xmlFree(name);
				}
				/* No contents found in root directory */
				goto done_scanning;
			}
		}
		xmlFree(name);
	}

done_scanning:
	*entry_count = count;

	/* Check for tape/file errors */
	if (ret >= 0) {
		if (ctx->err_code || ctx->errno_fd) {
			ret = ctx->err_code ? ctx->err_code : ctx->errno_fd;
		} else if (ret == 0 && !ctx->saw_file_mark) {
			ret = LTFS_NO_TRAIL_FM;
		} else {
			ret = 0;
		}
	}

out_free_reader:
	xmlFreeTextReader(reader);
out_free_buf:
	xmlFreeParserInputBuffer(read_buf);
out_free_ctx:
	if (ctx->fd >= 0)
		xml_release_file_lock(vol->index_cache_path_r, ctx->fd, bk, false);
	free(ctx->buf);
	free(ctx);

	return ret;
}

/**
 * Parse incremental index XML from tape with streaming callback
 * @param eod_pos End of data position of the current partition
 * @param callback Function to call for each parsed entry
 * @param user_data User data to pass to callback
 * @param entry_count Pointer to store actual entry count
 * @param vol LTFS volume
 * @return 0 on success, LTFS_NO_TRAIL_FM if parsing succeeded but no file mark was encountered,
 *         or a negative value on error.
 */
int xml_incindex_from_tape(uint64_t eod_pos,
							incindex_entry_callback_t callback,
							void *user_data,
							int *entry_count,
							struct ltfs_volume *vol)
{
	int ret, bk = -1;
	struct tc_position current_pos;
	struct xml_input_tape *ctx;
	xmlParserInputBufferPtr read_buf;
	xmlTextReaderPtr reader;
	xmlChar *name;
	int type;

	CHECK_ARG_NULL(callback, -LTFS_NULL_ARG);
	CHECK_ARG_NULL(entry_count, -LTFS_NULL_ARG);
	CHECK_ARG_NULL(vol, -LTFS_NULL_ARG);

	*entry_count = 0;

	/* Save current position */
	ret = tape_get_position(vol->device, &current_pos);
	if (ret < 0) {
		ltfsmsg(ALX0020E, ret);
		return ret;
	}

	/* Allocate XML input context */
	ctx = calloc(1, sizeof(struct xml_input_tape));
	if (!ctx) {
		ltfsmsg(ALC0002E, "xml_incindex_from_tape_streaming: ctx");
		return -LTFS_NO_MEMORY;
	}

	ctx->vol = vol;
	ctx->current_pos = current_pos.block;
	ctx->eod_pos = eod_pos;
	ctx->buf_size = vol->label->blocksize;

	/* Allocate read buffer */
	ctx->buf = malloc(ctx->buf_size);
	if (!ctx->buf) {
		ltfsmsg(ALC0002E, "xml_incindex_from_tape_streaming: buffer");
		free(ctx);
		return -LTFS_NO_MEMORY;
	}

	/* Try to get index cache */
	ctx->fd = -1;
	if (vol->index_cache_path_r) {
		ret = xml_acquire_file_lock(vol->index_cache_path_r, &ctx->fd, &bk, false);
		if (ret < 0 || ctx->fd < 0) {
			ctx->fd = -1;
		}
	}

	/* Create XML reader */
	read_buf = xmlParserInputBufferCreateIO(xml_input_tape_read_callback,
											xml_input_tape_close_callback,
											ctx, XML_CHAR_ENCODING_NONE);
	if (!read_buf) {
		ltfsmsg(ALX0021E);
		ret = -LTFS_LIBXML2_FAILURE;
		goto out_free_ctx;
	}

	reader = xmlNewTextReader(read_buf, NULL);
	if (!reader) {
		ltfsmsg(ALX0022E);
		ret = -LTFS_LIBXML2_FAILURE;
		goto out_free_buf;
	}

	/* Find ltfsindex tag */
	ret = xmlTextReaderRead(reader);
	while (ret == 1 && xmlTextReaderNodeType(reader) != XML_READER_TYPE_ELEMENT)
		ret = xmlTextReaderRead(reader);

	if (ret < 0) {
		ltfsmsg(ALX0023E, ret);
		ret = -LTFS_LIBXML2_FAILURE;
		goto out_free_reader;
	}

	name = xmlTextReaderName(reader);
	if (!name || xmlStrcmp(name, BAD_CAST "ltfsincrementalindex") != 0) {
		if (name) {
			ltfsmsg(ALX0024E, (char *)name);
			xmlFree(name);
		} else {
			ltfsmsg(ALX0024E, "NULL");
		}
		ret = -LTFS_INDEX_INVALID;
		goto out_free_reader;
	}
	xmlFree(name);

	/* Find contents tag */
	while ((ret = xmlTextReaderRead(reader)) == 1) {
		type = xmlTextReaderNodeType(reader);
		if (type == XML_READER_TYPE_ELEMENT) {
			name = xmlTextReaderName(reader);
			if (xmlStrcmp(name, BAD_CAST "contents") == 0) {
				xmlFree(name);
				break;
			}
			xmlFree(name);
		}
	}

	if (ret <= 0) {
		ltfsmsg(ALX0117E);
		ret = -LTFS_INDEX_INVALID;
		goto out_free_reader;
	}

	/* Parse contents with streaming callback */
	ret = _xml_parse_incindex_contents(reader, callback, user_data,
									   entry_count, vol);

	/* Check for tape/file errors */
	if (ret >= 0) {
		if (ctx->err_code || ctx->errno_fd) {
			if (ctx->err_code) ret = ctx->err_code;
			else if (ctx->errno_fd) ret = ctx->errno_fd;
		} else if (ret == 0) {
			if (!ctx->saw_file_mark) {
				ret = LTFS_NO_TRAIL_FM;
			}
		}
	}

out_free_reader:
	xmlFreeTextReader(reader);
out_free_buf:
	xmlFreeParserInputBuffer(read_buf);
out_free_ctx:
	if (ctx->fd >= 0)
		xml_release_file_lock(vol->index_cache_path_r, ctx->fd, bk, false);
	free(ctx->buf);
	free(ctx);

	return ret;
}
