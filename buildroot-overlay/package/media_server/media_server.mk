################################################################################
#
# media_server
#
# The container half of libmux: ireader/media-server's libmov, libmpeg and
# libflv, built as one static archive.
#
# Only those three of the repository's dozen or so sub-libraries are built.
# They are the ones that read and write containers, they depend on nothing but
# libc, and leaving the rest out keeps the RTSP/RTMP/SIP stacks - which this
# board gets from live555 instead - from being compiled at all.
#
#   libmov    MP4 and fragmented MP4, both directions
#   libmpeg   MPEG-TS, both directions
#   libflv    Annex B <-> length prefix, and avcC / hvcC
#
# Static on purpose: libmux links it in, so the board gets one shared object
# instead of two, and nothing else on the system can accidentally depend on a
# third party ABI.
#
################################################################################

# Pinned to a commit rather than a branch: upstream publishes no release
# tarballs, and a moving target is not something a firmware build should have.
MEDIA_SERVER_VERSION = c0463893bc509e65bea9f4f76be68c1f89ccdfcf
MEDIA_SERVER_SITE = https://github.com/ireader/media-server.git
MEDIA_SERVER_SITE_METHOD = git
MEDIA_SERVER_LICENSE = MIT
MEDIA_SERVER_LICENSE_FILES = LICENSE
MEDIA_SERVER_INSTALL_STAGING = YES
MEDIA_SERVER_INSTALL_TARGET = NO

MEDIA_SERVER_LIBS = libmov libmpeg libflv

# Each sub-library keeps private headers next to its sources, so both
# directories are on the include path.
#
# -DNDEBUG is not optional. mov-reader.c defines MOV_READER_BOX_TREE
# unconditionally and the debug branch it guards still refers to a
# mov_box_t.level that upstream has since removed, so the file only compiles
# with the assert-free build selected. It is what we want anyway: that branch
# prints the whole box tree to stdout.
MEDIA_SERVER_CFLAGS = $(TARGET_CFLAGS) -O2 -DNDEBUG -fPIC -w \
	$(foreach l,$(MEDIA_SERVER_LIBS),-I$(@D)/$(l)/include -I$(@D)/$(l)/source)

# mpeg4-aac-asc.c does not compile at all: mpeg4_aac_cpe_parse() hands &bits -
# a mpeg4_bits_t** - to functions that take a mpeg4_bits_t*, which GCC 14
# rejects outright where older compilers only warned. It parses an AAC
# AudioSpecificConfig and nothing here reaches it: neither libmov nor libmpeg
# references a symbol from it, and libmux never asks for one. A missing symbol
# at link time would say so immediately, so leaving it out is safe in the way
# that silencing the diagnostic would not be.
MEDIA_SERVER_EXCLUDE = %/mpeg4-aac-asc.c

# test/ is skipped too: it is the only place in these three libraries that
# reaches outside them, for ireader's separate "sdk" repository.
define MEDIA_SERVER_BUILD_CMDS
	rm -f $(@D)/libmediacontainer.a
	$(foreach l,$(MEDIA_SERVER_LIBS), \
		$(foreach s,$(filter-out $(MEDIA_SERVER_EXCLUDE), \
				$(wildcard $(@D)/$(l)/source/*.c)), \
			$(TARGET_CC) $(MEDIA_SERVER_CFLAGS) -c $(s) \
				-o $(s).o$(sep)))
	$(TARGET_AR) rcs $(@D)/libmediacontainer.a \
		$(foreach l,$(MEDIA_SERVER_LIBS),$(@D)/$(l)/source/*.c.o)
endef

define MEDIA_SERVER_INSTALL_STAGING_CMDS
	$(INSTALL) -d $(STAGING_DIR)/usr/include/media-server
	$(foreach l,$(MEDIA_SERVER_LIBS), \
		$(INSTALL) -m 0644 $(@D)/$(l)/include/*.h \
			$(STAGING_DIR)/usr/include/media-server/$(sep))
	$(INSTALL) -D -m 0644 $(@D)/libmediacontainer.a \
		$(STAGING_DIR)/usr/lib/libmediacontainer.a
endef

$(eval $(generic-package))
