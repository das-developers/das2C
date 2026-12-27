# Feature settings: works out what goes into this build
#
# das3/features.h has the defaults for each operating system.  Naming a
# feature on the make command line overrides one:
#
#    make DFT=no
#    make OS=wasm DFT=no
#
# A setting given to make becomes -DDAS2C_NAME=1 or 0 in FEATURE_DEFS.  The
# final value of every feature, given or not, is then read back out of the
# header, so makefiles can test $(DFT) and the defaults are written down in
# only one place.
#
# Included by Makefile and emscripten.mak.  Set FEATURES_CC first if $(CC)
# isn't yet the compiler for the system being built for.

FEATURES_CC?=$(CC)

# The names come from features.c, see there to add one
FEATURES:=$(shell sed -n 's/^DAS2C_FEATURE \([A-Z_0-9]*\) .*/\1/p' buildfiles/features.c)

# An unclear answer isn't guessed at: DFT=off quietly read as yes would link a
# GPL library for someone who said not to
$(foreach f,$(FEATURES),$(if $(filter-out yes no,$($(f))),\
 $(error $(f)=$($(f)) is not a setting, use $(f)=yes or $(f)=no)))

# Expanded here, before the loop below gives every feature a value
FEATURE_DEFS:=$(strip $(foreach f,$(FEATURES),\
 $(if $(filter yes,$($(f))),-DDAS2C_$(f)=1)$(if $(filter no,$($(f))),-DDAS2C_$(f)=0)))

# Cleaning needs neither the answer nor a compiler
ifneq ($(if $(MAKECMDGOALS),$(filter-out clean distclean,$(MAKECMDGOALS)),build),)

# Preprocessors write output even after an #error, so go by the exit status
FEATURE_VALS:=$(shell t=$$($(FEATURES_CC) -E -I. $(FEATURE_DEFS) buildfiles/features.c) \
 && echo "$$t" | awk '$$1 == "DAS2C_FEATURE" {print $$2 "=" ($$3 ? "yes" : "no")}')

# The compiler has already printed why
ifneq ($(words $(FEATURE_VALS)),$(words $(FEATURES)))
$(error Can't build with these features: $(FEATURE_DEFS))
endif

$(foreach v,$(FEATURE_VALS),$(eval $(subst =,:=,$(v))))

endif
