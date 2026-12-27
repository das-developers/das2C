# das2C makefile for MacOS, Apple Silicon and Intel
#
# Run via the top level Makefile, which includes this file on Darwin:
#
#   make                               Static library and programs
#   make test                          Build, then run the tests
#   make PREFIX=/opt/das install       Programs and schemas
#   make PREFIX=/opt/das dev_install   Adds libdas3.a and headers
#
# Add SHARED=yes to any of the above for programs that run on a dynamic
# libdas3, built in build_dyn.$(N_ARCH), see the top level Makefile.
#
# The SPICE and CDF programs are built by default, add SPICE=no and/or CDF=no
# to any of the above to leave them out.  DFT=no leaves out the transform
# code and FFTW, see the top level Makefile.
#
# Dependencies are found or fetched as follows:
#
#   fftw3, openssl:  From Homebrew (brew install fftw openssl@3).  Set
#      FFTW_DIR and OPENSSL_DIR to use copies installed elsewhere.
#
#   OPENSSL=source:  The OpenSSL source distribution is downloaded and built
#      as static libraries under $(DEPS_DIR)/openssl instead, and Homebrew's
#      is not used.  For builds that have to run without Homebrew, or on
#      older MacOS versions than Homebrew supports, such as Python wheels.
#
#   expat, zlib:  From the MacOS SDK, installed with the Xcode command line
#      tools.
#
#   CSPICE:  From CSPICE_INC and CSPICE_LIB when set, otherwise the NAIF
#      toolkit for this machine's architecture is downloaded to
#      $(DEPS_DIR)/cspice
#
#   CDF:  From CDF_INC and CDF_LIB when set, otherwise the SPDF source
#      distribution is downloaded and built under $(DEPS_DIR)
#
#   Only distclean removes $(DEPS_DIR), clean leaves the downloads alone.
#
# Apple's clang honors MACOSX_DEPLOYMENT_TARGET from the environment, set it
# to build for older MacOS versions than the one running the build.  Static
# dependencies must have been built for the same, or an older, target.

# Export name of md5sum command, the test scripts use it
MD5SUM=md5 -r
export MD5SUM

# Set by the top level Makefile, which includes this file.  Read on its own
# (make -f) every output path would start at /, so refuse.
ifeq ($(BUILD_DIR),)
$(error buildfiles/Darwin.mak is included by Makefile, run make from the top of the source tree)
endif

BD=$(BUILD_DIR)

##############################################################################
# Upstream Source dependencies

# arm64 or x86_64, selects the downloaded CSPICE build and the CDF build type
MAC_ARCH:=$(shell uname -m)

LOC_CDF_DIST:=cdf39_1-dist
LOC_CDF_URL:=https://spdf.gsfc.nasa.gov/pub/software/cdf/dist/cdf39_1/linux/$(LOC_CDF_DIST)-cdf.tar.gz

# OPENSSL=source only.  3.5 is OpenSSL's long term support series, fixed
# until 2030-04-08.  The checksum is the one published with the release on
# GitHub and on openssl.org.  The commented URL is a copy of the same file,
# for if the upstream one goes away.
LOC_OPENSSL_DIST:=openssl-3.5.9
LOC_OPENSSL_URL:=https://github.com/openssl/openssl/releases/download/$(LOC_OPENSSL_DIST)/$(LOC_OPENSSL_DIST).tar.gz
#LOC_OPENSSL_URL:=https://space.physics.uiowa.edu/spdr/packages/source/$(LOC_OPENSSL_DIST).tar.gz
LOC_OPENSSL_SHA256:=603f5602e2eef00d77fbd429d34dcd5822bb301757a1bc9cdb24c670f1eb859a

ifeq ($(MAC_ARCH),arm64)
LOC_CSPICE_URL:=https://naif.jpl.nasa.gov/pub/naif/toolkit/C/MacM1_OSX_clang_64bit/packages/cspice.tar.Z
LOC_CDF_ENV:=arm64
LOC_OPENSSL_TARG:=darwin64-arm64
else
LOC_CSPICE_URL:=https://naif.jpl.nasa.gov/pub/naif/toolkit/C/MacIntel_OSX_AppleC_64bit/packages/cspice.tar.Z
LOC_CDF_ENV:=x86_64
LOC_OPENSSL_TARG:=darwin64-x86_64
endif

# Absolute, OpenSSL's Configure requires it.  The libraries are given to the
# linker by path so that no other libssl on the search path can stand in.
ifeq ($(OPENSSL),source)
LOC_OPENSSL_INST:=$(CURDIR)/$(DEPS_DIR)/openssl
LOC_OPENSSL_LIB:=$(LOC_OPENSSL_INST)/lib/libssl.a
endif

ifeq ($(BLD_CDF),1)
CDF_INC:=$(DEPS_DIR)/$(LOC_CDF_DIST)/src/include
CDF_LIB:=$(DEPS_DIR)/$(LOC_CDF_DIST)/src/lib/libcdf.a
endif

# Downstream packages (das2py) take libcdf.dylib from $(BD) so that they run
# the same CDF version these programs link.  It's copied there, never
# installed.  The CDF build puts the .dylib beside the .a, set CDF_SO when a
# supplied CDF_LIB doesn't have one there.
ifeq ($(CDF),yes)
CDF_SO?=$(dir $(CDF_LIB))libcdf.dylib
CDF_SO_REDIST:=$(BD)/libcdf.dylib
endif

ifeq ($(BLD_CSPICE),1)
CSPICE_INC:=./$(DEPS_DIR)/cspice/include
CSPICE_LIB:=./$(DEPS_DIR)/cspice/lib/cspice.a
endif


##############################################################################
# Project definitions

TARG=libdas3

# File lists are shared with Linux.mak and windows.mak, add new sources there
include buildfiles/sources.mak

SRCS:=$(notdir $(LIB_SRCS))
HDRS:=$(notdir $(LIB_HDRS))

UTIL_PROGS:=$(basename $(notdir $(UTIL_SRCS)))

TEST_PROGS:=$(basename $(notdir $(TEST_SRCS)))

CDF_PROGS:=$(basename $(notdir $(CDF_UTIL_SRCS)))

ifeq ($(SPICE),yes)
UTIL_PROGS:=$(UTIL_PROGS) $(basename $(notdir $(SPICE_UTIL_SRCS)))
TEST_PROGS:=$(TEST_PROGS) $(basename $(notdir $(SPICE_TEST_SRCS)))
endif

ifeq ($(CDF),yes)
UTIL_PROGS:=$(UTIL_PROGS) $(CDF_PROGS)
endif

# DFT=no, see the top level Makefile.  dft.c is the only source that calls
# FFTW, and das2_psd the only program that needs dft.c.
ifneq ($(DFT),yes)
SRCS:=$(filter-out $(notdir $(DFT_SRCS)),$(SRCS))
UTIL_PROGS:=$(filter-out das2_psd,$(UTIL_PROGS))
endif

# NET=no.  These programs take URLs or test the network sources
ifneq ($(NET),yes)
SRCS:=$(filter-out $(notdir $(NET_SRCS)),$(SRCS))
UTIL_PROGS:=$(filter-out das_fetch das3_info das3_cdf,$(UTIL_PROGS))
TEST_PROGS:=$(filter-out TestAuth TestCatalog TestCat TestCredMngr TestHttp,$(TEST_PROGS))
endif

##############################################################################
# Build definitions

# -Wno-deprecated needed for OpenSSL, removed when call to ERR_load_BIO_strings is fixed
WARNINGS:=-Wall -Werror -Wno-deprecated-declarations

DEFINES:=-DWISDOM_FILE=/etc/fftw/wisdom -D_XOPEN_SOURCE=600

DEFINES:=$(DEFINES) $(FEATURE_DEFS)

# Without dft.c nothing calls FFTW, so it isn't linked
ifeq ($(DFT),yes)
FFTW_LNK:=-lfftw3
else
FFTW_LNK:=
endif

# Optimization and debug info.  Override on the command line, packagers pass
# their own flags here.
OPTFLAGS=-O2 -g


# Conda build does NOT set the include and lib directories within the
# compiler script itself, it merely exports ENV vars. This is unfortunate
# because it means makefiles must be altered to work with anaconda.

ifeq ($(CONDA_BUILD_STATE),)
# Non conda build, fftw and openssl come from Homebrew.  Use the keg paths
# under opt so that other Homebrew libraries aren't swept into the link.

CC=clang

BREW_PREFIX:=$(shell brew --prefix 2>/dev/null)
FFTW_DIR?=$(BREW_PREFIX)/opt/fftw

# override, since an OPENSSL_DIR given on the command line would otherwise
# send the compiler and linker somewhere other than the one built here
#
# ld64 has no --exclude-libs, see Linux.mak.  -hidden-l links a static
# library with its names hidden instead, so that OpenSSL's stay out of the
# SHARED=yes library's exports.  It finds the archive by search, and OpenSSL
# is built here with no-shared, so the archive is all it can find there.
ifeq ($(OPENSSL),source)
override OPENSSL_DIR:=$(LOC_OPENSSL_INST)
ifeq ($(SHARED),yes)
SSL_LNK:=-L$(LOC_OPENSSL_INST)/lib -Wl,-hidden-lssl -Wl,-hidden-lcrypto
else
SSL_LNK:=$(LOC_OPENSSL_INST)/lib/libssl.a $(LOC_OPENSSL_INST)/lib/libcrypto.a
endif
else
OPENSSL_DIR?=$(BREW_PREFIX)/opt/openssl@3
SSL_LNK:=-L$(OPENSSL_DIR)/lib -lssl -lcrypto
endif

# Only the network sources and xport.c's TLS call OpenSSL
ifneq ($(NET),yes)
SSL_LNK:=
endif

# With DFT=no Homebrew's fftw is not looked for and may be absent
FFTW_INCDIR:=
FFTW_LIBDIR:=
ifeq ($(DFT),yes)
ifeq ($(wildcard $(FFTW_DIR)/include/fftw3.h),)
$(warning fftw3.h not found under $(FFTW_DIR), run: brew install fftw, or set FFTW_DIR)
endif
FFTW_INCDIR:=-I$(FFTW_DIR)/include
FFTW_LIBDIR:=-L$(FFTW_DIR)/lib
endif
ifneq ($(OPENSSL),source)
ifeq ($(wildcard $(OPENSSL_DIR)/include/openssl/ssl.h),)
$(warning openssl not found under $(OPENSSL_DIR), run: brew install openssl@3, or set OPENSSL_DIR)
endif
endif

CFLAGS= $(WARNINGS) $(OPTFLAGS) $(DEFINES) -fPIC -std=c99 -I. \
 $(FFTW_INCDIR) -I$(OPENSSL_DIR)/include

CTESTFLAGS=$(CFLAGS)

LFLAGS= $(FFTW_LIBDIR) $(FFTW_LNK) -lexpat $(SSL_LNK) -lz -lm -lpthread

else

CFLAGS:=-std=c99 $(WARNINGS) -I. -Wno-format-security $(DEFINES) $(CFLAGS)
CTESTFLAGS=-std=c99 -I. $(CFLAGS)

LFLAGS:=$(LDFLAGS) $(FFTW_LNK) -lexpat -lssl -lcrypto -lz -lm -lpthread

endif

# Emit a .d beside each .o naming every header that object included.  The -MP
# option adds a phony target per header so deleting one doesn't wedge the build
# with "No rule to make target".
CFLAGS:=$(CFLAGS) -MMD -MP

# What the library itself links, taken before CSPICE joins LFLAGS below since
# no library source calls CSPICE
LIB_LFLAGS:=$(LFLAGS)

ifeq ($(SPICE),yes)
LFLAGS:=$(CSPICE_LIB) $(LFLAGS)
CFLAGS:=$(CFLAGS) -I$(CSPICE_INC)
endif

# How the utility programs link libdas3, PROG_LIB being the file they wait on.
#
# SHARED=yes, see the top level Makefile and the same block in Linux.mak.
# The full version is in the file name and the install name, and there are
# no shorter names linked to it.  Undefined names are a link error for a
# MacOS dylib without being asked.  -dead_strip_dylibs drops libdas3 from a
# program that calls nothing in it.
#
# Programs find the library at @rpath, which is RUNPATH, then @loader_path,
# their own directory.  The first is for the install, the second for the
# tests: they run the programs from $(BD), and MacOS clears
# DYLD_LIBRARY_PATH on the way through /bin/sh, so the Linux.mak way of
# pointing them there does not work here.
ifeq ($(SHARED),yes)
DYN_LIB:=$(TARG).$(DAS_VER).dylib
RUNPATH?=@loader_path/$(INST_BIN_TO_LIB)
PROG_LIB:=$(BD)/$(DYN_LIB)
PROG_LNK:=$(LDFLAGS) -Wl,-dead_strip_dylibs $(PROG_LIB) -Wl,-rpath,$(RUNPATH) \
 -Wl,-rpath,@loader_path $(if $(filter yes,$(SPICE)),$(CSPICE_LIB)) -lz -lm -lpthread
else
PROG_LIB:=$(BD)/$(TARG).a
PROG_LNK=$(PROG_LIB) $(LFLAGS)
endif


##############################################################################
# Derived definitions

BUILD_OBJS= $(patsubst %.c,$(BD)/%.o,$(SRCS))

UTIL_OBJS= $(patsubst %,$(BD)/%.o,$(UTIL_PROGS))

INST_HDRS= $(patsubst %.h,$(DESTDIR)$(INST_INC)/das3/%.h,$(HDRS))

BUILD_UTIL_PROGS= $(patsubst %,$(BD)/%, $(UTIL_PROGS))

INST_UTIL_PROGS= $(patsubst %,$(DESTDIR)$(INST_NAT_BIN)/%, $(UTIL_PROGS))

SCHEMAS:=$(notdir $(wildcard schema/*.xsd))

INST_SCHEMAS= $(patsubst %,$(DESTDIR)$(INST_SHARE)/das2C/%, $(SCHEMAS))

BUILD_TEST_PROGS = $(patsubst %,$(BD)/%, $(TEST_PROGS))

##############################################################################
# Pattern Rules

# Pattern rule for building object files from C source files.  Everything
# else waits on the library, and the library waits on the downloaded CSPICE
# and CDF headers, keeping parallel builds (make -j) in order.
# Library objects hide everything not marked DAS_API, so the shared library
# exports what a Windows DLL does.  The same objects go into $(TARG).a, where
# visibility has no effect on a static link.
$(BD)/%.o:das3/%.c | $(BD) build_dep
	$(CC) -c $(CFLAGS) -fvisibility=hidden -o $@ $<

$(BD)/%.o:utilities/%.c $(BD)/$(TARG).a | $(BD)
	$(CC) -c $(CFLAGS) -o $@ $<

$(BD)/%:$(BD)/%.o $(PROG_LIB) | $(BD)
	$(CC) $(CFLAGS) $< $(PROG_LNK) -o $@

# Pattern rule for building single file test and example programs
$(BD)/%:test/%.c $(BD)/$(TARG).a | $(BD)
	$(CC) $(CTESTFLAGS) $< $(BD)/$(TARG).a $(LFLAGS) -o $@

# The BSD install program has no -D option for creating leading directories,
# so the install rules make them first.

# Pattern rule for installing static libraries
$(DESTDIR)$(INST_NAT_LIB)/%.a:$(BD)/%.a
	install -d -m 775 $(dir $@)
	install -m 664 $< $@

# Pattern rule for installing stream schemas
$(DESTDIR)$(INST_SHARE)/das2C/%.xsd:schema/%.xsd
	install -d -m 775 $(dir $@)
	install -m 664 $< $@

# Pattern rule for installing library header files
$(DESTDIR)$(INST_INC)/das3/%.h:das3/%.h
	install -d -m 775 $(dir $@)
	install -m 664 $< $@

# Pattern rule for installing binaries
$(DESTDIR)$(INST_NAT_BIN)/%:$(BD)/%
	install -d -m 775 $(dir $@)
	install -m 775 $< $@


# Direct make not to nuke the intermediate .o files.  Only the program objects
# are intermediates, the library objects are explicit prerequisites of the
# archive.  Listing those too would let a missing one, say the object for a
# newly added source, go unbuilt while the archive looks up to date.
.SECONDARY: $(UTIL_OBJS)
.PHONY: test test_more test_net build

## Explicit Rules  ###########################################################

# Programs link $(TARG).a, or with SHARED=yes the dynamic library, which is
# built only then.  $(TARG).a is built both ways, the tests link it.
build: build_dep $(BD)/$(TARG).a $(PROG_LIB) $(BUILD_UTIL_PROGS) $(BUILD_TEST_PROGS) | $(BD)
build_static: build

$(BD):
	@if [ ! -e "$(BD)" ]; then echo mkdir $(BD); \
        mkdir $(BD); chmod g+w $(BD); fi

$(DEPS_DIR):
	@if [ ! -e "$(DEPS_DIR)" ]; then echo mkdir $(DEPS_DIR); \
        mkdir $(DEPS_DIR); chmod g+w $(DEPS_DIR); fi

# Records which objects make up the library.  A source dropped from the list
# changes that set without making any object newer than the archive, so make
# alone would keep a stale one.  The file is rewritten only when the set
# differs.
$(BD)/lib_members: FORCE | $(BD)
	@echo '$(BUILD_OBJS)' | cmp -s - $@ || echo '$(BUILD_OBJS)' > $@

# The explicit feature settings.  Rewritten only when they change, so that
# switching to DFT=no and back recompiles without a make clean.
$(BD)/features: FORCE | $(BD)
	@echo '$(FEATURE_DEFS)' | cmp -s - $@ || echo '$(FEATURE_DEFS)' > $@

$(BUILD_OBJS): $(BD)/features

FORCE:
.PHONY: FORCE

# The source's git description for daslib_version().  Asked only when this
# directory is the top of its own repository, so a copy of the sources inside
# some other checkout does not report that project's commit.  The stamp file
# is rewritten only when the description changes: a commit rebuilds util.o,
# a plain rebuild does not.  Without git, ver_p.h answers instead.
GIT_DESC:=$(shell [ "$$(git rev-parse --show-toplevel 2>/dev/null)" = "$(CURDIR)" ] && git describe --tags --always --dirty 2>/dev/null)

$(BD)/git_desc: FORCE | $(BD)
	@echo '$(GIT_DESC)' | cmp -s - $@ || echo '$(GIT_DESC)' > $@

$(BD)/util.o:das3/util.c $(BD)/git_desc | $(BD) build_dep
	$(CC) -c $(CFLAGS) -fvisibility=hidden $(if $(GIT_DESC),-DDAS_GIT_DESC='"$(GIT_DESC)"') -o $@ $<

$(BD)/$(TARG).a:$(BUILD_OBJS) $(BD)/lib_members | $(BD)
	rm -f $@
	ar rcs $@ $(BUILD_OBJS)

ifeq ($(SHARED),yes)
$(BD)/$(DYN_LIB):$(BUILD_OBJS) $(BD)/lib_members | $(BD)
	$(CC) -dynamiclib $(CFLAGS) -o $@ $(BUILD_OBJS) \
	 -install_name @rpath/$(DYN_LIB) $(LIB_LFLAGS)
endif

# Robert's tagged das1 reader breaks strict-aliasing expectations for C99
# and thus should not be optimized least it provide incorrect output.
# An explicit override to build a debug version instead is provided here.
$(BD)/das2_from_tagged_das1.o:utilities/das2_from_tagged_das1.c $(BD)/$(TARG).a | $(BD)
	$(CC) -c $(CFLAGS) -O0 -fno-strict-aliasing -o $@ $<

# override pattern rule for das2_bin_ratesec.c, it hase two object files
$(BD)/das2_bin_ratesec:$(BD)/das2_bin_ratesec.o $(BD)/via.o $(PROG_LIB)
	$(CC) $(CFLAGS) $(BD)/das2_bin_ratesec.o $(BD)/via.o $(PROG_LNK) -o $@

cdf:$(BD)/das3_cdf $(BD)/das3_from_cdf $(BD)/das2_from_cdf

# The CDF programs, and the file model the das?_from_cdf programs share,
# compile against CDF's headers.  Compiled and linked in separate steps so
# they link libdas3 the same way as the other programs.  libcdf.a goes before
# libdas3, it needs the -lm and -lz that come after.
CDF_OBJS:=$(patsubst %,$(BD)/%.o,$(CDF_PROGS))

$(CDF_OBJS) $(BD)/cdfmodel.o:$(BD)/%.o:utilities/%.c $(BD)/$(TARG).a | $(BD)
	@if [ "$(CDF_INC)" = "" ] ; then echo "CDF_INC not set, for example /usr/local/include"; exit 3; fi
	$(CC) -c $(CFLAGS) -Wno-unused -I$(CDF_INC) -o $@ $<

$(BD)/cdfmodel.o $(BD)/das3_from_cdf.o $(BD)/das2_from_cdf.o:utilities/cdfmodel.h

$(BD)/das3_cdf:$(BD)/das3_cdf.o $(PROG_LIB) | $(BD)
	@if [ "$(CDF_LIB)" = "" ] ; then echo "CDF_LIB not set, for example /usr/local/lib/libcdf.a"; exit 3; fi
	$(CC) $(CFLAGS) $< $(CDF_LIB) $(PROG_LNK) -o $@

$(BD)/das3_from_cdf $(BD)/das2_from_cdf:%:%.o $(BD)/cdfmodel.o $(PROG_LIB) | $(BD)
	@if [ "$(CDF_LIB)" = "" ] ; then echo "CDF_LIB not set, for example /usr/local/lib/libcdf.a"; exit 3; fi
	$(CC) $(CFLAGS) $< $(BD)/cdfmodel.o $(CDF_LIB) $(PROG_LNK) -o $@

# Dependencies to fetch and build, plus the libcdf.dylib copy however CDF got
# here
_DEPS:=
ifeq ($(BLD_CSPICE),1)
_DEPS+=$(CSPICE_LIB)
endif
ifeq ($(BLD_CDF),1)
_DEPS+=$(CDF_LIB)
endif
ifeq ($(CDF),yes)
_DEPS+=$(CDF_SO_REDIST)
endif
ifeq ($(OPENSSL),source)
_DEPS+=$(LOC_OPENSSL_LIB)
endif

build_dep:$(_DEPS)

$(CSPICE_LIB): $(DEPS_DIR)/cspice.tar
	cd $(DEPS_DIR) && tar -mxf cspice.tar

# Checked on every build, see the same rule in Linux.mak for why
ifeq ($(BLD_CDF),1)
$(CDF_SO_REDIST): $(CDF_SO)

# The dylib comes out of the CDF library build, the empty recipe keeps make -j
# from looking for another way to make it
$(CDF_SO): $(CDF_LIB) ;
endif

$(CDF_SO_REDIST): FORCE | $(BD)
	@if [ ! -f "$(CDF_SO)" ]; then \
		echo "WARNING: $(CDF_SO) not found, downstream packages won't find libcdf.dylib in $(BD)"; \
		rm -f $@; \
	elif ! cmp -s "$(CDF_SO)" $@; then \
		echo "cp $(CDF_SO) $@"; cp "$(CDF_SO)" $@; \
	fi

$(DEPS_DIR)/cspice.tar: | $(DEPS_DIR)
	curl -f -L $(LOC_CSPICE_URL) > $(DEPS_DIR)/cspice.tar.Z
	uncompress $(DEPS_DIR)/cspice.tar.Z

# CDF's own tools need curses, the library does not.  Without a full Xcode
# install the CDF makefile prints xcodebuild errors while probing for an Xcode
# version, these are harmless.
$(CDF_LIB): $(DEPS_DIR)/$(LOC_CDF_DIST)
	cd $(DEPS_DIR)/$(LOC_CDF_DIST) && $(MAKE) OS=macosx ENV=$(LOC_CDF_ENV) \
	 CURSES=no FORTRAN=no all

$(DEPS_DIR)/$(LOC_CDF_DIST): | $(DEPS_DIR)
	curl -f -L $(LOC_CDF_URL) > $(DEPS_DIR)/$(LOC_CDF_DIST)-cdf.tar.gz
	cd $(DEPS_DIR) && tar -xf $(LOC_CDF_DIST)-cdf.tar.gz

# OPENSSL=source.  Static libraries only (no-shared) with the providers
# compiled into libcrypto (no-module), so nothing has to be found at run
# time.  The openssl program, tests and man pages aren't needed here.
#
# --openssldir is where OpenSSL looks for openssl.cnf when it starts.  Its
# default, under --prefix, would put this build directory's path into every
# program; /usr/local/ssl is OpenSSL's own default without a prefix.  das2C
# doesn't verify server certificates, so no CA files are needed there.
#
# MACOSX_DEPLOYMENT_TARGET reaches clang here from the environment too.  Run
# make distclean after changing it, these libraries aren't rebuilt for it.
# DESTDIR is cleared so a staged install can't move them out of the link.
# The license text goes beside them for packagers, as LICENSES/openssl.txt
# in das2C's Windows packages.
ifeq ($(OPENSSL),source)
$(LOC_OPENSSL_LIB): | $(DEPS_DIR)/$(LOC_OPENSSL_DIST)
	cd $(DEPS_DIR)/$(LOC_OPENSSL_DIST) && ./Configure $(LOC_OPENSSL_TARG) \
	 no-shared no-module no-apps no-tests no-docs \
	 --prefix=$(LOC_OPENSSL_INST) --libdir=lib --openssldir=/usr/local/ssl
	cd $(DEPS_DIR)/$(LOC_OPENSSL_DIST) && $(MAKE) build_libs
	cd $(DEPS_DIR)/$(LOC_OPENSSL_DIST) && $(MAKE) DESTDIR= install_dev
	cp $(DEPS_DIR)/$(LOC_OPENSSL_DIST)/LICENSE.txt $(LOC_OPENSSL_INST)/LICENSE.txt

# Checked before unpacking, and kept under a .part name until it passes
$(DEPS_DIR)/$(LOC_OPENSSL_DIST): | $(DEPS_DIR)
	curl -f -L $(LOC_OPENSSL_URL) > $(DEPS_DIR)/$(LOC_OPENSSL_DIST).tar.gz.part
	echo "$(LOC_OPENSSL_SHA256)  $(DEPS_DIR)/$(LOC_OPENSSL_DIST).tar.gz.part" | shasum -a 256 -c
	mv $(DEPS_DIR)/$(LOC_OPENSSL_DIST).tar.gz.part $(DEPS_DIR)/$(LOC_OPENSSL_DIST).tar.gz
	cd $(DEPS_DIR) && tar -xzf $(LOC_OPENSSL_DIST).tar.gz
endif

# Run tests

# Fixture lists mirror Linux.mak; see the comment there for why both wildcards
# are load bearing and why notimp_/reject_/ex28 drop out.
V3_FIXTURES := \
 $(filter-out examples/ex28_%,$(wildcard examples/*.d3b examples/*.d3t)) \
 $(filter-out test/streams/notimp_% test/streams/reject_%,$(wildcard test/streams/*.d3b test/streams/*.d3t))

V2_FIXTURES := $(wildcard test/streams/*.d2s test/streams/*.d2t examples/*.d2s examples/*.d2t)

# The SPICE and CDF test sets run whenever those features are built in.
TEST_SETS:=test_main
ifeq ($(SPICE),yes)
TEST_SETS:=$(TEST_SETS) test_spice
endif
ifeq ($(CDF),yes)
TEST_SETS:=$(TEST_SETS) test_cdf
endif
ifeq ($(SHARED),yes)
TEST_SETS:=$(TEST_SETS) test_shared
endif
ifeq ($(NET),yes)
test:$(TEST_SETS)
else
# Most of the suite reads its fixtures with das3_info, which NET=no leaves out
test:
	@echo "ERROR: make test needs the programs that NET=no leaves out" ; exit 1
endif

# SHARED=yes only, see the same target in Linux.mak.  MacOS prefixes C names
# with an underscore.
.PHONY: test_shared
test_shared: $(BD)/$(DYN_LIB) $(BD)/das3_info
	@echo "INFO: Checking that $(DYN_LIB) exports no names from static dependencies..."
	@if nm -gU $(BD)/$(DYN_LIB) | \
	  grep -E ' _(SSL_|EVP_|OPENSSL_|CRYPTO_|ERR_|BIO_|fftw_|XML_)'; then \
		echo "ERROR: the names above leaked into $(DYN_LIB)"; exit 1; \
	fi
	@echo "INFO: Checking that the programs link $(DYN_LIB)..."
	@otool -L $(BD)/das3_info | grep -q '@rpath/$(DYN_LIB)' || \
	  { echo "ERROR: $(BD)/das3_info does not link $(DYN_LIB)"; exit 1; }


test_main: $(BD) $(BD)/$(TARG).a $(BUILD_TEST_PROGS) $(BUILD_UTIL_PROGS)
	@echo "INFO: Running unit test for errors and logging, $(BD)/TestLog..."
	@$(BD)/TestLog
	@echo "INFO: Running unit test for command line helpers, $(BD)/TestArgs..."
	@$(BD)/TestArgs
	@echo "INFO: --- variable layer first: fastest, highest value, no goldens ---"
	@echo "INFO: Running unit test for the value layer, $(BD)/TestValue..."
	@$(BD)/TestValue
	@echo "INFO: Running unit test for the datum layer, $(BD)/TestDatum..."
	@$(BD)/TestDatum
	@echo "INFO: Running unit test for the DasGen value sources, $(BD)/TestGen..."
	@$(BD)/TestGen
	@echo "INFO: Running unit test for the DasForm formalisms, $(BD)/TestForm..."
	@$(BD)/TestForm
	@echo "INFO: Running unit test for complex arithmetic, $(BD)/TestCplx..."
	@$(BD)/TestCplx
	@echo "INFO: Running unit test for the DasVar layer, $(BD)/TestVar..."
	@$(BD)/TestVar
	@echo "INFO: Running unit test for DasVar bulk reads, $(BD)/TestVarSubset..."
	@$(BD)/TestVarSubset
	@echo "INFO: Running unit test for the DasDim container, $(BD)/TestDim..."
	@$(BD)/TestDim
	@echo "INFO: Running unit test for descriptor property storage, $(BD)/TestDesc..."
	@$(BD)/TestDesc
	@echo "INFO: Running unit test to test units, $(BD)/TestUnits..."
	@$(BD)/TestUnits
	@echo "INFO: Running unit test for TT2000 leap seconds, $(BD)/TestTT2000..."
	@$(BD)/TestTT2000
	@echo "INFO: Running unit test for dynamic arrays, $(BD)/TestArray..."
	@$(BD)/TestArray
	@echo "INFO: --- datasets, streams and iteration ---"
	@echo "INFO: Running unit test for dataset shape/length merge, $(BD)/TestDs..."
	@$(BD)/TestDs
	@echo "INFO: Running unit test for in-memory accumulation, $(BD)/TestAccum..."
	@$(BD)/TestAccum
	@echo "INFO: Running unit test for dataset loader, $(BD)/das3_info..."
	@$(BD)/das3_info -q examples/ex07_cassini_rpws_wbr.d2s
	@echo "INFO: Running unit test for stream parsing over all fixtures, $(BD)/TestV3Read..."
	$(BD)/TestV3Read test/streams/tag_test.dNt $(V2_FIXTURES) $(V3_FIXTURES)
	@echo "INFO: Running unit test for push parsing vs. pull parsing, $(BD)/TestFeed..."
	$(BD)/TestFeed test/streams/tag_test.dNt $(V2_FIXTURES) $(V3_FIXTURES)
	@echo "INFO: Running unit test for ragged and unique iteration, $(BD)/TestIter..."
	$(BD)/TestIter
	@echo "INFO: Running unit test for ragged binary re-encode, $(BD)/TestRaggedEncode..."
	$(BD)/TestRaggedEncode examples/ex30_cassini_ragged_notlast.d3b \
	examples/ex31_efi_ragged_vec.d3b examples/ex32_marsis_2d_ragged.d3b \
	examples/ex34_ragged_fixstr.d3b examples/ex38_wbr_wfrm_tags.d3b \
	examples/ex39_sandwich.d3b
	@echo "INFO: Running unit test for filter dataset ops (copy/swap), $(BD)/TestFilter..."
	$(BD)/TestFilter
	$(BD)/TestUri $(BD)/uri_tplt
	@echo "INFO: Running unit test for credentials manager, $(BD)/TestCredMngr..."
	@$(BD)/TestCredMngr $(BD)
	@echo "INFO: Running unit test for byte transports, $(BD)/TestXport..."
	@$(BD)/TestXport $(BD)
	@echo "INFO: Running unit test for catalog walks over local nodes, $(BD)/TestWalk..."
	@$(BD)/TestWalk
	@echo "INFO: Running unit test for catalog sessions over local nodes, $(BD)/TestCat..."
	@$(BD)/TestCat
	@echo "INFO: Running unit test for source descriptions and requisitions, $(BD)/TestSource..."
	@$(BD)/TestSource
	@echo "INFO: Running unit test for the URL parser, $(BD)/TestHttp..."
	@$(BD)/TestHttp
	@echo "INFO: Running unit test for exception names and out-of-band writers, $(BD)/TestOob..."
	@$(BD)/TestOob
	@echo "INFO: Running unit test for library calls from several threads, $(BD)/TestThreads..."
	@$(BD)/TestThreads
	@echo "INFO: --- golden-file comparisons (a mismatch here stops only the goldens) ---"
	env DIFFCMD=diff test/das1_fxtime_test.sh $(BD)
	test/das2_ascii_test1.sh $(BD)
	test/das2_ascii_test2.sh $(BD)
	test/das2_bin_avgsec_test1.sh $(BD)
	test/das2_bin_avgsec_test2.sh $(BD)
	test/das2_bin_avgsec_test3.sh $(BD)
	test/das2_bin_peakavgsec_test1.sh $(BD)
	test/das2_from_das1_test1.sh $(BD)
	test/das2_from_das1_test2.sh $(BD)
	test/das2_histo_test1.sh $(BD)
	test/das_prop_test.sh $(BD)
	test/das3_text_test.sh $(BD)
	test/das3_csv_test.sh $(BD)
	test/das3_info_test.sh $(BD)
	test/das3_from_das2_test.sh $(BD)
	test/das3_bin_avgsec_test.sh $(BD)
	test/das3_cache_rdr_test.sh $(BD)
	test/das_fetch_test.sh $(BD)            # test/das_fetch/*.json nodes -> query URLs, offline
	@echo "INFO: Running unit test for CSVs with variable length item data, $(BD)/das3_csv"
	$(BD)/das3_csv < examples/ex21_tracers_cdpu_status.d3b > $(BD)/ex21_tracers_cdpu_status.csv
	@echo "INFO: ==============================================="
	@echo "INFO: All core test programs completed without errors"
	@echo "INFO: ==============================================="
	@echo "INFO: Network tests not run here, see make test_net"

# Tests that reach real das servers over the internet.  Kept out of
# 'make test' so a server outage can't turn it red; run before a release.
#
#   TestCatalog  walks the das2.org catalog from the compiled in seed and
#                loads nodes by location.  Writes no files.
#
#   das3_cache_rdr_net_test.sh  builds small caches from live servers with
#                das_fetch and das3_bin_avgsec, plays them back with
#                das3_cache_rdr and compares to single fetches.
test_net: $(BD) $(BD)/TestCatalog $(BUILD_UTIL_PROGS)
	@echo "INFO: Running unit test for the catalog over the network, $(BD)/TestCatalog..."
	@$(BD)/TestCatalog
	test/das3_cache_rdr_net_test.sh $(BD)

# Stretch fixtures, see Linux.mak.  This target does not fail the build on its own.
# Tests that need more than a C toolchain and bash.  Not in 'make test', so
# the base suite runs anywhere the library builds; run these by hand or in
# a job that has the extras.
#
#   das_cache_test.sh  node cache revalidation against a local HTTP server
#                      written in python3: a second run makes no request,
#                      an aged copy is renewed by a 304, a changed node is
#                      fetched again, an unreachable server leaves the old
#                      copy in use
test_more: $(BD)/das_fetch
	test/das_cache_test.sh $(BD)

.PHONY: future
future: $(BD) $(BD)/TestV3Read
	@echo "INFO: Stretch fixtures we don't expect to read yet (test/streams/notimp_*):"
	@found=0; for f in test/streams/notimp_*.d3b test/streams/notimp_*.d3t; do \
		[ -e "$$f" ] || continue; found=1; \
		if $(BD)/TestV3Read "$$f" >/dev/null 2>&1; then \
			echo "  NOW PASSES -- promote it out of notimp_: $$f"; \
		else \
			echo "  unimplemented (expected): $$f"; \
		fi; \
	done; \
	[ $$found -eq 1 ] || echo "  (none present)"

# TestCdf reads CDFs back with the CDF library alone, so it links like das3_cdf
# rather than through the generic test rule.  See Linux.mak for the fixtures
# left out and why.
$(BD)/TestCdf:test/TestCdf.c $(BD)/$(TARG).a | $(BD)
	$(CC) $(CTESTFLAGS) -Wno-unused -I$(CDF_INC) -o $@ $< $(BD)/$(TARG).a $(CDF_LIB) $(LFLAGS)

test_cdf:$(BD) $(BD)/das3_cdf $(BD)/das3_from_cdf $(BD)/das2_from_cdf $(BD)/TestCdf $(BD)/$(TARG).a
	@echo "INFO: Testing CDF creation"
	$(BD)/das3_cdf -l warning -i examples/ex12_sounder_xyz.d3t -o $(BD) -r
	@echo "INFO: CDF was created"
	@echo "INFO: Testing composite variables in CDF output (labels, units, C-order flattening)"
	$(BD)/das3_cdf -l warning -i examples/ex15_vector_frame.d3t -o $(BD) -r
	$(BD)/das3_cdf -l warning -i examples/ex15_vector_frame.d3t -o $(BD)/ex15_mapped.cdf -r -p FRAME_NAME:COORD_FRAME
	@echo "INFO: Testing das extension attributes and a CDF round trip (ex20)"
	$(BD)/das3_cdf -l warning -i examples/ex20_tracers_aci.d3t -o $(BD) -r
	$(BD)/das3_from_cdf -l warning $(BD)/ex20_tracers_aci.cdf > $(BD)/ex20_rt.d3b
	$(BD)/das3_cdf -l warning -i $(BD)/ex20_rt.d3b -o $(BD)/ex20_rt.cdf -r
	$(BD)/das3_cdf -l warning -i examples/ex40_rotation.d3b -o $(BD) -r
	$(BD)/das3_cdf -l warning -i examples/ex41_quaternion.d3b -o $(BD) -r
	$(BD)/das3_cdf -l warning -i examples/ex42_plain_tensor.d3b -o $(BD) -r
	$(BD)/das3_cdf -l warning -i examples/ex43_msc_complex_cal.d3b -o $(BD) -r
	$(BD)/das3_cdf -l warning -i examples/ex43_msc_complex_cal.d3b -o $(BD)/ex43_keep.cdf -r -k
	test/das3_cdf_group_test.sh $(BD)       # plotGroup: dataset groups through CDF files
	test/das2_from_cdf_rank_test.sh $(BD)   # -A, -S: rank 3 into a das2 packet
	$(BD)/TestCdf $(BD)

test_spice:$(BD) $(BD)/$(TARG).a $(BUILD_TEST_PROGS) $(BUILD_UTIL_PROGS)
	@echo "INFO: Running unit test for spice error redirect, $(BD)/TestSpice..."
	@$(BD)/TestSpice


# With SHARED=yes the programs need the dynamic library in INST_NAT_LIB
INST_DYN_LIB:=
ifeq ($(SHARED),yes)
INST_DYN_LIB:=$(DESTDIR)$(INST_NAT_LIB)/$(DYN_LIB)

$(INST_DYN_LIB):$(BD)/$(DYN_LIB)
	install -d -m 775 $(dir $@)
	install -m 755 $< $@
endif

# Programs and schemas.  With CDF=yes and SPICE=yes UTIL_PROGS already holds
# the CDF and SPICE programs.
install:bin_install

bin_install:$(INST_UTIL_PROGS) $(INST_SCHEMAS) $(INST_DYN_LIB)

# What a program needs to compile and link against the library, on top of
# the above.  libdas3.a only, the dynamic library is not for linking against.
dev_install:bin_install $(DESTDIR)$(INST_NAT_LIB)/$(TARG).a $(INST_HDRS)

.PHONY: install bin_install dev_install


# Documentation ##############################################################
doc:$(BD)/html

# The version shown in the docs, from the one place it is kept
DOC_VER=$(shell sed -n 's/.*"version-string": *"\([^"]*\)".*/\1/p' vcpkg.json)

$(BD)/html:$(BD) $(BD)/$(TARG).a
	@cd $(BD)
	(cat Doxyfile; echo "HTML_OUTPUT = $@ "; echo "PROJECT_NUMBER = $(DOC_VER)") | doxygen -

install_doc:$(INST_DOC)/das2C

clean_doc:
	-rm -r $(BD)/html

$(INST_DOC)/das2C:$(BD)/html
	-mkdir -p $(INST_DOC)
	@if [ -e "$(INST_DOC)/das2C" ]; then rm -r $(INST_DOC)/das2C; fi
	cp -r $(BD)/html $(INST_DOC)/das2C


# Cleanup ####################################################################
# Same split as Linux.mak: all of $(BD) is ours, $(DEPS_DIR) costs a re-fetch
clean:
	if [ -d "$(BD)" ] ; then rm -r $(BD) ; fi

distclean: clean
	if [ -d "$(DEPS_DIR)" ] ; then rm -r $(DEPS_DIR) ; fi


## Automatic dependency tree generation for C code ###########################

# Pull in the .d files clang wrote (see -MMD above) for automated header
# dependency tracking per *.o file
#
# On a fresh tree the wildcard finds nothing and everything gets compiled
-include $(wildcard $(BD)/*.d)
