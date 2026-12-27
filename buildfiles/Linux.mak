# Export name of md5sum command (needed to make sub-scipts work on MacOS)

MD5SUM=md5sum
export MD5SUM

# Set by the top level Makefile, which includes this file.  Read on its own
# (make -f) every output path would start at /, so refuse.
ifeq ($(BUILD_DIR),)
$(error buildfiles/Linux.mak is included by Makefile, run make from the top of the source tree)
endif

BD=$(BUILD_DIR)

# Plain make builds everything.  Said outright because make otherwise takes
# the first explicit target in the file, wherever a new rule happens to land.
.DEFAULT_GOAL:=build

##############################################################################
# Upstream Source dependencies

# You may already have libcdf.a and cspice.a in your build tree for other
# parts of your project.  If so use them by setting CSPICE_INC, CSPICE_LIB,
# CDF_INC and CDF_LIB.  If not, you can issue make build_dep first and
# dependency sources will be downloaded and built in $(DEPS_DIR), which
# only distclean removes.

LOC_CDF_DIST:=cdf39_1-dist
LOC_CDF_URL:=https://spdf.gsfc.nasa.gov/pub/software/cdf/dist/cdf39_1/linux/$(LOC_CDF_DIST)-cdf.tar.gz
LOC_CSPICE_URL:=https://naif.jpl.nasa.gov/pub/naif/toolkit//C/PC_Linux_GCC_64bit/packages/cspice.tar.Z

# OPENSSL=source: the OpenSSL source distribution is downloaded and built as
# static libraries under $(DEPS_DIR)/openssl, and the system's libssl and
# libcrypto are not linked.  For binaries that have to run on distributions
# other than the one that built them, such as a MATLAB mex file or a Python
# wheel, since OpenSSL's shared library names differ between releases.  The
# system's OpenSSL stays the default.  Needs perl, for OpenSSL's Configure.
#
# The version, URL and checksum are the same as in Darwin.mak, see there.
LOC_OPENSSL_DIST:=openssl-3.5.9
LOC_OPENSSL_URL:=https://github.com/openssl/openssl/releases/download/$(LOC_OPENSSL_DIST)/$(LOC_OPENSSL_DIST).tar.gz
#LOC_OPENSSL_URL:=https://space.physics.uiowa.edu/spdr/packages/source/$(LOC_OPENSSL_DIST).tar.gz
LOC_OPENSSL_SHA256:=603f5602e2eef00d77fbd429d34dcd5822bb301757a1bc9cdb24c670f1eb859a

# Absolute, OpenSSL's Configure requires it.  The libraries are given to the
# linker by path so that no other libssl on the search path can stand in.
# Old glibc keeps dlopen() in libdl, which a static libcrypto needs named.
ifeq ($(OPENSSL),source)
LOC_OPENSSL_INST:=$(CURDIR)/$(DEPS_DIR)/openssl
LOC_OPENSSL_LIB:=$(LOC_OPENSSL_INST)/lib/libssl.a
SSL_INC:=-I$(LOC_OPENSSL_INST)/include
SSL_LNK:=$(LOC_OPENSSL_INST)/lib/libssl.a $(LOC_OPENSSL_INST)/lib/libcrypto.a -ldl
else
SSL_INC:=
SSL_LNK:=-lssl -lcrypto
endif

ifeq ($(BLD_CDF),1)
CDF_INC:=$(DEPS_DIR)/$(LOC_CDF_DIST)/src/include
CDF_LIB:=$(DEPS_DIR)/$(LOC_CDF_DIST)/src/lib/libcdf.a
endif

# Downstream packages (das2py, dasflex) take libcdf.so from $(BD) so that they
# run the same CDF version these programs link.  It's copied there, never
# installed.  The CDF build puts the .so beside the .a, set CDF_SO when a
# supplied CDF_LIB doesn't have one there.
ifeq ($(CDF),yes)
CDF_SO?=$(dir $(CDF_LIB))libcdf.so
CDF_SO_REDIST:=$(BD)/libcdf.so
endif

ifeq ($(BLD_CSPICE),1)
CSPICE_INC:=./$(DEPS_DIR)/cspice/include
CSPICE_LIB:=./$(DEPS_DIR)/cspice/lib/cspice.a
endif


##############################################################################
# Project definitions

TARG=libdas3

# File lists are shared with windows.mak, add new sources there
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

LEX=flex
YACC=bison

# -Wno-deprecated needed for OpenSSL, removed when call to ERR_load_BIO_strings is fixed

# -Wno-stringop-truncation needed because I use string trucation all the time
#    intentianally and make sure it's null terminated anyway, so this error
#    doesn't apply

# -Wformat -Wformat-security on explicitly because Ubuntu's gcc enables them
#    by default and RHEL's does not, so non-literal format strings would only
#    break the build on Debian derivatives

# -Wundef stops on a DAS2C_* feature test that never saw das3/features.h,
#    which would otherwise read as 0

WARNINGS:=-Wall -Werror -Wno-deprecated-declarations -Wno-stringop-truncation \
 -Wformat -Wformat-security -Wundef

#-Wno-format-security


DEFINES:=-DWISDOM_FILE=/etc/fftw/wisdom -D_XOPEN_SOURCE=600 -Wno-format-truncation

DEFINES:=$(DEFINES) $(FEATURE_DEFS)

# Without dft.c nothing calls FFTW, so it isn't linked
ifeq ($(DFT),yes)
FFTW_LNK:=-lfftw3
else
FFTW_LNK:=
endif

# Only the network sources and xport.c's TLS call OpenSSL
ifneq ($(NET),yes)
SSL_LNK:=
endif

# Optimization and debug info.  Override on the command line, packagers pass
# their distribution's flags here.  The symbols stay in: rpm and deb builds
# split them out into separate debug packages on their own.
OPTFLAGS=-O2 -g


# Conda build does NOT set the include and lib directories within the
# compiler script itself, it merely exports ENV vars. This is unfortunate
# because it means makefiles must be altered to work with anaconda.

ifeq ($(CONDA_BUILD_STATE),)

CC=gcc 

CFLAGS= $(WARNINGS) $(OPTFLAGS) $(DEFINES) -fPIC -std=c99  -I. $(SSL_INC)

#-fstack-protector-strong

#CTESTFLAGS=-Wall -fPIC -std=c99 -ggdb -I. $(CFLAGS)
CTESTFLAGS=$(CFLAGS)

# LDFLAGS is for packagers, rpm and deb builds pass their hardening flags
# (PIE, full RELRO) here.  Unset in a plain build.
LFLAGS= $(LDFLAGS) $(FFTW_LNK) -lexpat $(SSL_LNK) -lz -lm -lpthread

else

CFLAGS:=-std=c99 $(WARNINGS) -I. $(SSL_INC) -Wno-format-security $(DEFINES) $(CFLAGS)
CTESTFLAGS=-std=c99 -I. $(CFLAGS)

LFLAGS:=$(LDFLAGS) $(FFTW_LNK) -lexpat $(SSL_LNK) -lz -lm -lpthread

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
# SHARED=yes, see the top level Makefile.  The full version is in the file
# name and the soname, and there are no libdas3.so or libdas3.so.3 links, so
# nothing outside a package can say -ldas3 and pick it up.  That says there
# is no ABI promise: a program runs on the libdas3 it was linked with.
#
# --exclude-libs keeps the names in any static archive linked into the
# library (OpenSSL with OPENSSL=source, expat or FFTW if a packager points
# LIBRARY_PATH at static ones) out of its export table, so it exports the
# DAS_API names alone, as das3.dll does.  -z defs makes a missing dependency
# a link error instead of a load error.
#
# The programs call none of OpenSSL, expat or FFTW directly, so those are not
# on their link lines and a program that starts calling one fails to link.
# CSPICE and CDF are, for the programs that use them, static as before.
# --as-needed drops libdas3 from a program that calls nothing in it.
#
# RUNPATH is where an installed program looks for the library, relative to
# its own directory by default so the install can move.  Set another one as
# RUNPATH='$ORIGIN/...', quoted for the shell; make takes it as written.
# --enable-new-dtags because RHEL's ld writes the older DT_RPATH without it,
# Ubuntu's DT_RUNPATH, and only DT_RUNPATH yields to LD_LIBRARY_PATH.
ifeq ($(SHARED),yes)
DYN_LIB:=$(TARG).so.$(DAS_VER)
ifeq ($(origin RUNPATH),undefined)
RUNPATH:=$$ORIGIN/$(INST_BIN_TO_LIB)
endif
PROG_LIB:=$(BD)/$(DYN_LIB)
PROG_LNK:=$(LDFLAGS) -Wl,--as-needed $(PROG_LIB) -Wl,--enable-new-dtags \
 '-Wl,-rpath,$(value RUNPATH)' \
 $(if $(filter yes,$(SPICE)),$(CSPICE_LIB)) -lz -lm -lpthread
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

# The legacy sources are not part of the library, people copy them into their
# own programs.  They are built here only so test_legacy can show that those
# copies still compile and work against the current library.
LEGACY_OBJS:=$(BD)/legacy/das1.o $(BD)/legacy/send.o $(BD)/legacy/cli.o
LEGACY_PROGS:=$(BD)/legacy/TestCompat $(BD)/legacy/TestSend \
 $(BD)/legacy/ex_das_cli $(BD)/legacy/ex_das_ephem

# Keep the objects, otherwise make deletes them as intermediates
.SECONDARY: $(LEGACY_OBJS)

$(BD)/legacy: | $(BD)
	mkdir -p $@

$(BD)/legacy/%.o:legacy/%.c | $(BD)/legacy
	$(CC) -c $(CFLAGS) -Ilegacy -o $@ $<

$(BD)/legacy/%:legacy/%.c $(LEGACY_OBJS) $(BD)/$(TARG).a | $(BD)/legacy
	$(CC) $(CTESTFLAGS) -Ilegacy $< $(LEGACY_OBJS) $(BD)/$(TARG).a $(LFLAGS) -o $@

# Pattern rule for installing static libraries
$(DESTDIR)$(INST_NAT_LIB)/%.a:$(BD)/%.a
	install -D -m 664 $< $@
	
# Pattern rule for installing stream schemas
$(DESTDIR)$(INST_SHARE)/das2C/%.xsd:schema/%.xsd
	install -D -m 664 $< $@

# Pattern rule for installing library header files
$(DESTDIR)$(INST_INC)/das3/%.h:das3/%.h
	install -D -m 664 $< $@	 

# Pattern rule for installing binaries
$(DESTDIR)$(INST_NAT_BIN)/%:$(BD)/%
	install -D -m 775 $< $@	 
	

# Direct make not to nuke the intermediate .o files.  Only the program objects
# are intermediates, the library objects are explicit prerequisites of the
# archive.  Listing those too would let a missing one, say the object for a
# newly added source, go unbuilt while the archive looks up to date.
.SECONDARY: $(UTIL_OBJS)
.PHONY: test test_more test_net test_legacy build

## Explicit Rules  ###########################################################

# Programs link $(TARG).a, or with SHARED=yes the shared library, which is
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

# Start fresh, ar never drops members whose sources were renamed or deleted
$(BD)/$(TARG).a:$(BUILD_OBJS) $(BD)/lib_members | $(BD)
	rm -f $@
	ar rc $@ $(BUILD_OBJS)
	
ifeq ($(SHARED),yes)
$(BD)/$(DYN_LIB):$(BUILD_OBJS) $(BD)/lib_members | $(BD)
	$(CC) -shared $(CFLAGS) -o $@ $(BUILD_OBJS) -Wl,-soname,$(DYN_LIB) \
	 -Wl,-z,defs -Wl,--exclude-libs,ALL $(LIB_LFLAGS)
endif

# Robert's tagged das1 reader breaks strict-aliasing expectations for C99
# and thus should not be optimized least it provide incorrect output. 
# An explicit override to build a debug version instead is provided here.
# -Wno-error since distribution flags carry -D_FORTIFY_SOURCE, which needs
# optimization and warns at -O0.  That warning is expected here.
$(BD)/das2_from_tagged_das1.o:utilities/das2_from_tagged_das1.c $(BD)/$(TARG).a | $(BD)
	$(CC) -c $(CFLAGS) -O0 -Wno-error -fno-strict-aliasing -o $@ $<
	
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

# Dependencies to fetch and build, plus the libcdf.so copy however CDF got here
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
	cd $(DEPS_DIR) && tar -mxvf cspice.tar

# Checked on every build, since CDF_LIB may now point at a different CDF than
# the copy came from.  The copy is rewritten only when the contents differ, so
# its time stamp tells downstream makefiles when to repackage.  A static-only
# CDF leaves no copy at all rather than a stale one.
ifeq ($(BLD_CDF),1)
$(CDF_SO_REDIST): $(CDF_SO)
endif

$(CDF_SO_REDIST): FORCE | $(BD)
	@if [ ! -f "$(CDF_SO)" ]; then \
		echo "WARNING: $(CDF_SO) not found, downstream packages won't find libcdf.so in $(BD)"; \
		rm -f $@; \
	elif ! cmp -s "$(CDF_SO)" $@; then \
		echo "cp $(CDF_SO) $@"; cp "$(CDF_SO)" $@; \
	fi

$(DEPS_DIR)/cspice.tar: | $(DEPS_DIR)
	curl -f -L $(LOC_CSPICE_URL) > $(DEPS_DIR)/cspice.tar.Z
	uncompress $(DEPS_DIR)/cspice.tar.Z

# CDF's own tools need curses, the library does not.  Leaving them text-only
# keeps ncurses headers off the list of things a default build requires.
$(CDF_LIB): $(DEPS_DIR)/$(LOC_CDF_DIST)
	cd $(DEPS_DIR)/$(LOC_CDF_DIST) && $(MAKE) OS=linux ENV=gnu CURSES=no \
	 FORTRAN=no all

# The shared library comes out of the same CDF build.  Without saying so,
# make -j looks for libcdf.so before that build has made it and stops.  The
# empty recipe keeps make from searching for some other way to build it.
ifeq ($(BLD_CDF),1)
$(CDF_SO): $(CDF_LIB) ;
endif

$(DEPS_DIR)/$(LOC_CDF_DIST): | $(DEPS_DIR)
	curl -f -L $(LOC_CDF_URL) > $(DEPS_DIR)/$(LOC_CDF_DIST)-cdf.tar.gz
	cd $(DEPS_DIR) && tar -xvf $(LOC_CDF_DIST)-cdf.tar.gz

# OPENSSL=source.  Static libraries only (no-shared) with the providers
# compiled into libcrypto (no-module), so nothing has to be found at run
# time.  The openssl program, tests and man pages aren't needed here.
# Configure is given no target and picks the one for this machine.
#
# -fPIC is said outright because these archives also go into shared objects,
# a mex file or a Python extension, and that link fails without it.
#
# --openssldir is where OpenSSL looks for openssl.cnf when it starts.  Its
# default, under --prefix, would put this build directory's path into every
# program; /usr/local/ssl is OpenSSL's own default without a prefix.  It is
# also not where any distribution keeps its own openssl.cnf, so a program
# built here starts the same way on all of them.  das2C doesn't verify
# server certificates, so no CA files are needed there.
#
# DESTDIR is cleared so a staged install can't move them out of the link.
# The license text goes beside them for packagers, as LICENSES/openssl.txt
# in das2C's Windows packages.
ifeq ($(OPENSSL),source)
$(LOC_OPENSSL_LIB): | $(DEPS_DIR)/$(LOC_OPENSSL_DIST)
	cd $(DEPS_DIR)/$(LOC_OPENSSL_DIST) && ./Configure \
	 no-shared no-module no-apps no-tests no-docs -fPIC \
	 --prefix=$(LOC_OPENSSL_INST) --libdir=lib --openssldir=/usr/local/ssl
	cd $(DEPS_DIR)/$(LOC_OPENSSL_DIST) && $(MAKE) build_libs
	cd $(DEPS_DIR)/$(LOC_OPENSSL_DIST) && $(MAKE) DESTDIR= install_dev
	cp $(DEPS_DIR)/$(LOC_OPENSSL_DIST)/LICENSE.txt $(LOC_OPENSSL_INST)/LICENSE.txt

# Checked before unpacking, and kept under a .part name until it passes
$(DEPS_DIR)/$(LOC_OPENSSL_DIST): | $(DEPS_DIR)
	curl -f -L $(LOC_OPENSSL_URL) > $(DEPS_DIR)/$(LOC_OPENSSL_DIST).tar.gz.part
	echo "$(LOC_OPENSSL_SHA256)  $(DEPS_DIR)/$(LOC_OPENSSL_DIST).tar.gz.part" | sha256sum -c
	mv $(DEPS_DIR)/$(LOC_OPENSSL_DIST).tar.gz.part $(DEPS_DIR)/$(LOC_OPENSSL_DIST).tar.gz
	cd $(DEPS_DIR) && tar -xzf $(LOC_OPENSSL_DIST).tar.gz
endif

# Run tests

# das3 read-regression fixtures, gathered from both stream directories.
# examples/ holds the ex??_* streams a user reads to learn the format; test/
# keeps the ones that exist only to be failed.  Two special classes drop out:
#
# 1) notimp_* examples we don't expect to read YET (see `make future`)
#
# 2) reject_* streams that are invalid by design (see test/das3_text_test.sh).
#
# ex28 is the held old-dialect reference pair (extension-codec case);
# it rejoins when the embedded= architecture lands.
V3_FIXTURES := \
 $(filter-out examples/ex28_%,$(wildcard examples/*.d3b examples/*.d3t)) \
 $(filter-out test/streams/notimp_% test/streams/reject_%,$(wildcard test/streams/*.d3b test/streams/*.d3t))

# das2 fixtures, likewise split across the two directories
V2_FIXTURES := $(wildcard test/streams/*.d2s test/streams/*.d2t examples/*.d2s examples/*.d2t)

# The SPICE and CDF test sets run whenever those features are built in.
TEST_SETS:=test_main test_legacy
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

# The SHARED=yes programs look for the library relative to where they will be
# installed, which finds nothing when the tests run them from $(BD), so every
# recipe gets $(BD) on the loader path.  The RUNPATH that installed programs
# use is not tested here, packagers check that.
ifeq ($(SHARED),yes)
export LD_LIBRARY_PATH:=$(CURDIR)/$(BD)$(if $(LD_LIBRARY_PATH),:$(LD_LIBRARY_PATH))
endif

# SHARED=yes only.  The library must export no names from a static archive
# linked into it, see --exclude-libs above; these are the prefixes of the
# ones that can be.  And the programs must actually run on it: das3_info
# calls into the library, so it must name it as NEEDED, and must carry the
# run path as DT_RUNPATH, see --enable-new-dtags above.
.PHONY: test_shared
test_shared: $(BD)/$(DYN_LIB) $(BD)/das3_info
	@echo "INFO: Checking that $(DYN_LIB) exports no names from static dependencies..."
	@if nm -D --defined-only $(BD)/$(DYN_LIB) | \
	  grep -E ' (SSL_|EVP_|OPENSSL_|CRYPTO_|ERR_|BIO_|fftw_|XML_)'; then \
		echo "ERROR: the names above leaked into $(DYN_LIB)"; exit 1; \
	fi
	@echo "INFO: Checking that the programs link $(DYN_LIB)..."
	@readelf -d $(BD)/das3_info | grep -q 'NEEDED.*\[$(DYN_LIB)\]' || \
	  { echo "ERROR: $(BD)/das3_info does not link $(DYN_LIB)"; exit 1; }
	@readelf -d $(BD)/das3_info | grep -q '(RUNPATH)' || \
	  { echo "ERROR: $(BD)/das3_info has no DT_RUNPATH"; exit 1; }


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
	env DIFFCMD=diff test/das1_fxtime_test.sh $(BD)  # test/das1_fxtime_output.txt (no stream fixture)
	test/das2_ascii_test1.sh $(BD)          # examples/ex04_voyager_pws_sa.d2s -> .d2t
	test/das2_ascii_test2.sh $(BD)          # test/streams/das2_swap_test.d2s -> .d2t (mixed endian)
	test/das2_asciiN_test.sh $(BD)          # generated asciiN streams, N=2..127 (issue #27)
	test/das2_repeat_header_test.sh $(BD)   # repeated das2 header under a new ID is rejected
	test/das2_bin_avgsec_test1.sh $(BD)     # examples/ex06_cassini_rpws_redef.d2s -> .d2t
	test/das2_bin_avgsec_test2.sh $(BD)     # examples/ex11_juno_fgm_scse.d2s -> .d2t
	test/das2_bin_avgsec_test3.sh $(BD)     # examples/ex09_juno_waves_survey.d2t -> .avg60.d2t
	test/das2_bin_peakavgsec_test1.sh $(BD)  # examples/ex05_vgr_pws_sa_peaks.d2s -> .d2t
	test/das2_from_das1_test1.sh $(BD)      # examples/ex01_polar_mfe.dsdf + .bin -> .d2t
	test/das2_from_das1_test2.sh $(BD)      # examples/ex02_galileo_sys3.dsdf + .bin -> .d2t
	test/das2_histo_test1.sh $(BD)          # examples/ex10_juno_waves_hfrh.d2t -> _histo.d2t
	test/das_prop_test.sh $(BD)             # test/streams/das3_test_props.d3t (its own gold)
	test/das3_text_test.sh $(BD)            # examples/ex22..ex40 (16 pairs) + test/streams/reject_*
	test/das3_csv_test.sh $(BD)             # examples/ex23_tracers_mag_hsk.d3b -> .csv
	test/das3_info_test.sh $(BD)            # examples/ex*.info golds for the dataset printers
	test/das3_from_das2_test.sh $(BD)       # examples/ex11 pass-through, metafile gold, reject
	test/das3_bin_avgsec_test.sh $(BD)       # ex09 vs das2_bin_avgsec gold, ex07, ex11, ex45
	test/das3_cache_rdr_test.sh $(BD)       # test/cache/efi_hsk blocks -> efi_hsk_sub.d3t
	test/das_fetch_test.sh $(BD)            # test/das_fetch/*.json nodes -> query URLs, offline
	@echo "INFO: Running unit test for CSVs with variable length item data, $(BD)/das3_csv"
	$(BD)/das3_csv < examples/ex21_tracers_cdpu_status.d3b > $(BD)/ex21_tracers_cdpu_status.csv
	@echo "INFO: ==============================================="
	@echo "INFO: All core test programs completed without errors"
	@echo "INFO: ==============================================="
	@echo "INFO: Network tests not run here, see make test_net"

# The legacy directory's copy-out files, built against the current library
test_legacy: $(LEGACY_PROGS)
	@echo "INFO: Running legacy test for v2.3.0 calls via das2_compat.h, $(BD)/legacy/TestCompat..."
	@$(BD)/legacy/TestCompat $(BD)
	CC='$(CC)' legacy/das2_compat_poison_test.sh $(BD)  # each poison macro must stop the build
	@echo "INFO: Running legacy test for the send.h writers, $(BD)/legacy/TestSend..."
	$(BD)/legacy/TestSend send 2 > $(BD)/oob_send.d2s && $(BD)/legacy/TestSend read $(BD)/oob_send.d2s
	$(BD)/legacy/TestSend send 3 > $(BD)/oob_send.d3t && $(BD)/legacy/TestSend read $(BD)/oob_send.d3t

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

# Stretch fixtures: valid v3.0 streams that hit a read path we haven't built yet, so we
# expect them to fail today.  Kept out of 'test' (which must stay green) and parked here
# so you can watch for one starting to pass -- that's the cue to promote it out of the
# notimp_ prefix into the regular suite.  This target does not fail the build on its own.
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

# Can't test CDF creation this way due to stupid embedded time stamps
# cmp $(BD)/ex12_sounder_xyz.cdf examples/ex12_sounder_xyz.cdf

# TestCdf reads CDFs back with the CDF library alone, so it links like das3_cdf
# rather than through the generic test rule.
#
# Known exclusions from the das3_cdf fixture set:
#   ex22: a rank 3 grid with coordinates that vary along the grid indices only;
#         no ISTP DEPEND layout fits it, a bespoke converter is the answer.
#   ex27: carries a byte run (blob), which das3_cdf does not write yet.
#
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

# Optional test.  Run test progs under valgrind.
# Not required because valgrind isn't installed everywhere.
.PHONY: leak_test
leak_test: $(BD)/$(TARG).a $(BD)/TestArray $(BD)/TestV3Read $(BD)/TestFilter \
 $(BD)/TestGen $(BD)/TestForm $(BD)/TestCplx $(BD)/TestVar $(BD)/TestVarSubset $(BD)/TestDim $(BD)/TestDs \
 $(BD)/TestIter $(BD)/TestRaggedEncode $(BD)/TestCredMngr $(BD)/TestDesc $(BD)/TestXport
	@command -v valgrind >/dev/null 2>&1 || { echo "ERROR: valgrind not found"; exit 1; }
	@rc=0; \
	for cmd in "$(BD)/TestArray" "$(BD)/TestV3Read $(V3_FIXTURES)" "$(BD)/TestFilter" \
	           "$(BD)/TestGen" "$(BD)/TestForm" "$(BD)/TestCplx" \
	           "$(BD)/TestVar" "$(BD)/TestVarSubset" "$(BD)/TestDim" "$(BD)/TestDs" "$(BD)/TestIter" \
	           "$(BD)/TestDesc" \
	           "$(BD)/TestCredMngr $(BD)" "$(BD)/TestXport $(BD)" \
	           "$(BD)/TestRaggedEncode examples/ex30_cassini_ragged_notlast.d3b examples/ex31_efi_ragged_vec.d3b examples/ex32_marsis_2d_ragged.d3b examples/ex34_ragged_fixstr.d3b examples/ex38_wbr_wfrm_tags.d3b examples/ex39_sandwich.d3b"; do \
		echo "INFO: valgrind $$cmd"; \
		valgrind --leak-check=full --log-file=$(BD)/leak.log $$cmd >/dev/null 2>&1; \
		grep -E "definitely lost|indirectly lost|ERROR SUMMARY" $(BD)/leak.log || true; \
		if grep -q "Invalid " $(BD)/leak.log; then \
			echo "FAIL: memory-safety violation:"; grep -A6 "Invalid " $(BD)/leak.log | head -20; rc=1; \
		fi; \
	done; \
	rm -f $(BD)/leak.log; \
	if [ $$rc -ne 0 ]; then echo "leak_test: FAILED (memory-safety violation)"; exit 1; fi; \
	echo "INFO: leak_test OK (no invalid access; review leak summaries above)"

test_spice:$(BD) $(BD)/$(TARG).a $(BUILD_TEST_PROGS) $(BUILD_UTIL_PROGS)
	@echo "INFO: Running unit test for spice error redirect, ET/UTC and vsys conventions, $(BD)/TestSpice..."
	@$(BD)/TestSpice


# With SHARED=yes the programs need the shared library in INST_NAT_LIB.  Mode
# 755, rpm skips debug info for shared libraries that aren't executable.
INST_DYN_LIB:=
ifeq ($(SHARED),yes)
INST_DYN_LIB:=$(DESTDIR)$(INST_NAT_LIB)/$(DYN_LIB)

$(INST_DYN_LIB):$(BD)/$(DYN_LIB)
	install -D -m 755 $< $@
endif

# Programs and schemas.  With CDF=yes and SPICE=yes UTIL_PROGS already holds
# the CDF and SPICE programs.
install:bin_install

bin_install:$(INST_UTIL_PROGS) $(INST_SCHEMAS) $(INST_DYN_LIB)

# What a program needs to compile and link against the library, on top of
# the above.  libdas3.a only, the shared library is not for linking against.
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
# Everything in $(BD) is ours, so clean takes all of it.  Downloads and the
# dependency builds live in $(DEPS_DIR) and cost a re-fetch, only distclean
# goes there.  The libcdf.so copy in $(BD) comes back with the next build.
clean:
	if [ -d "$(BD)" ] ; then rm -r $(BD) ; fi

distclean: clean
	if [ -d "$(DEPS_DIR)" ] ; then rm -r $(DEPS_DIR) ; fi


## Automatic dependency tree generation for C code ###########################

# Pull in the .d files gcc wrote (see -MMD above) for automated header
# dependency tracking per *.o file
#
# On a fresh tree the wildcard finds nothing and everything gets compiled
-include $(wildcard $(BD)/*.d)




