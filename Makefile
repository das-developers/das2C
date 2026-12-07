##############################################################################
# Generic definitions for: Native Programs
ifeq ($(PREFIX),)
ifeq ($(HOME),)
PREFIX:=$(USERPROFILE)
else
PREFIX=$(HOME)
endif
endif

ifeq ($(INST_ETC),)
INST_ETC=$(PREFIX)/etc
endif

ifeq ($(INST_SHARE),)
INST_SHARE=$(PREFIX)/share
endif

ifeq ($(INST_DOC),)
INST_DOC=$(INST_SHARE)/doc
endif

ifeq ($(N_ARCH),)
N_ARCH=/
#N_ARCH=$(shell uname).$(shell uname -m)
#N_ARCH:=$(subst /,_,$(N_ARCH))
endif

ifeq ($(INST_INC),)
INST_INC=$(PREFIX)/include
endif

ifeq ($(INST_NAT_BIN),)
INST_NAT_BIN=$(PREFIX)/bin/$(N_ARCH)
endif

ifeq ($(INST_NAT_LIB),)
INST_NAT_LIB=$(PREFIX)/lib/$(N_ARCH)
endif

# SPICE and CDF programs are part of the standard build, SPICE=no or CDF=no
# leaves them out (so does any value but "yes").
SPICE?=yes
CDF?=yes

# The transform code, das3/dft.c, and the FFTW library it calls are part of
# the standard build as well.  DFT=no (or any value but "yes") leaves both
# out, as buildfiles/emscripten.mak can: libdas3 then has no DasDft or DasPsd
# functions, and das2_psd, the one program that needs them, is not built.
# FFTW is GPL, so a program or module linked with it is too, see
# THIRD-PARTY.txt.  Run make clean when changing DFT: util.c has to be
# compiled again and make can't tell.
DFT?=yes

BLD_CSPICE=0
ifeq ($(SPICE),yes)
ifeq ($(CSPICE_INC),)
$(info CSPICE_INC not set, download CSPICE sources if needed)
BLD_CSPICE=1
endif
ifeq ($(CSPICE_LIB),)
$(info CSPICE_LIB not set, build CSPICE from source if needed)
BLD_CSPICE=1
endif
endif

BLD_CDF=0
ifeq ($(CDF),yes)
ifeq ($(CDF_INC),)
$(info CDF_INC not set, download CDF sources if needed)
BLD_CDF=1
endif
ifeq ($(CDF_LIB),)
$(info CDF_LIB not set, build CDF lib from sources if needed)
BLD_CDF=1
endif
endif

# SHARED=yes also builds libdas3 as a shared library, and the utility programs
# link it instead of libdas3.a, as the Windows builds do with das3.dll.  Linux
# and MacOS only.  It has a build directory of its own, so the two builds can
# sit side by side and neither one relinks the other.  The test and legacy
# programs link libdas3.a either way.  Any value but "yes" is the static build.
SHARED?=no

C_HDR_DIR:=$(CURDIR)
ifeq ($(SHARED),yes)
BUILD_DIR:=build_dyn.$(N_ARCH)
else
BUILD_DIR:=build.$(N_ARCH)
endif
C_BUILD_DIR:=$(CURDIR)/$(BUILD_DIR)

# The library version, from the one place it is kept.  The shared library's
# file name carries all of it, see the platform makefiles for why.
DAS_VER:=$(shell sed -n 's/.*"version-string": *"\([^"]*\)".*/\1/p' vcpkg.json)

# The path from INST_NAT_BIN to INST_NAT_LIB, "../lib" for the default
# layout, which the SHARED=yes programs use to find the library.  Done in make
# because MacOS realpath has no --relative-to.  Splitting on / also drops the
# empty parts N_ARCH=/ leaves.  Both must be absolute paths without . or ..
# parts.
_das_relpath=$(if $(and $(firstword $1),$(filter $(firstword $1),$(firstword $2))),$(call _das_relpath,$(wordlist 2,999,$1),$(wordlist 2,999,$2)),$(patsubst %,..,$1) $2)
_das_empty:=
_das_space:=$(_das_empty) $(_das_empty)
INST_BIN_TO_LIB:=$(subst $(_das_space),/,$(strip $(call _das_relpath,$(subst /, ,$(INST_NAT_BIN)),$(subst /, ,$(INST_NAT_LIB)))))

# Downloaded sources and the dependency builds made from them (CDF, CSPICE).
# Beside the build directory rather than in it, so clean can remove all of
# $(BUILD_DIR) and only distclean costs a re-download.
DEPS_DIR:=deps.$(N_ARCH)

##############################################################################
# Native Platform specific include

UNAME=$(shell uname -s)
BUILD_ARCH=$(shell uname).$(shell uname -m)
BUILD_ARCH:=$(subst /,_,$(BUILD_ARCH))

$(info Host architecture is $(BUILD_ARCH))

# Sub-Makes will need to access these directories
export PREFIX
export INST_ETC
export INST_SHARE
export INST_DOC
export INST_INC
export N_ARCH
export INST_NAT_BIN
export INST_NAT_LIB
export C_BUILD_DIR
export C_HDR_DIR

# The WebAssembly build is not selected here, use:
#
#   make -f buildfiles/emscripten.mak
#
# The windows build is not selected here either, use:
#
#   nmake /f buildfiles\windows.mak
#   -or-
#   cmake --preset default

include buildfiles/$(UNAME).mak
