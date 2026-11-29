# Building das2C on MacOS

das2C development on MacOS assumes Homebrew: it supplies fftw, OpenSSL and
the documentation tools.  The same makefile builds on Apple Silicon (arm64)
and Intel (x86_64) Macs.  In short:

1. Install the Xcode command line tools
2. Install Homebrew and the packages below
3. Clone das2C, then `make` and `make test`

The CSPICE and CDF libraries are downloaded and built by the makefile unless
`SPICE=no` and `CDF=no` are given.  A full Xcode install is not needed.

Programs and modules that have to run without Homebrew, such as the das3py
Python wheels, build OpenSSL from source instead, see the end of this note.


## 1. Install the Xcode command line tools

Log in on the Mac directly, not over ssh, and run:

```bash
$ xcode-select --install
```

This opens a graphical installer.  Afterwards check that the compiler is
present:

```bash
$ clang --version
```

The command line tools provide clang, GNU make 3.81, git, python3, and the
expat and zlib libraries.  Note that the `gcc` command on MacOS is clang
under another name.


## 2. Install Homebrew and the packages

Follow the instructions at <https://brew.sh>, then:

```bash
$ brew install fftw openssl@3      # to build
$ brew install doxygen graphviz    # to build the documentation, make doc
```

Homebrew installs under `/opt/homebrew` on Apple Silicon and `/usr/local` on
Intel.  The makefile asks `brew --prefix` which one applies.  To use fftw or
openssl from somewhere else, set `FFTW_DIR` and `OPENSSL_DIR` to the
directories holding their `include` and `lib` subdirectories.

Homebrew installs made before late 2026 may follow Homebrew's old `master`
branch, which it no longer updates.  If `brew` says "Homebrew's master branch
is no longer supported", run `brew update` once; it moves itself to `main`.
If that stops on files in the way, run
`git -C $(brew --prefix) checkout -f -B main origin/main` and then
`brew update`.  Installed packages and taps are not touched by either.


## 3. Build and test

```bash
$ git clone https://github.com/das-developers/das2C.git
$ cd das2C
$ make -j8
$ make test
```

Add `SPICE=no` and/or `CDF=no` to skip those programs, and `DFT=no` to leave
out the transform code and fftw.  To use existing copies of the toolkits, set
`CSPICE_INC`, `CSPICE_LIB`, `CDF_INC` and `CDF_LIB`, otherwise:

* CSPICE: The NAIF toolkit for this machine's architecture is downloaded to
  `deps./cspice`.

* CDF: The SPDF source distribution is downloaded and compiled under
  `deps./cdf39_1-dist`.  While it builds, the CDF makefile prints a few
  `xcodebuild requires Xcode` errors and `ld: warning: search path` messages
  as it probes for a full Xcode install.  These are harmless.

The test targets:

```bash
$ make test       # Offline, ends with "All core test programs completed..."
$ make test_net   # Reads the live das catalog at das2.org, run before a release
$ make test_more  # Node cache tests against a local server, needs python3
$ make future     # Lists the stream fixtures not expected to read yet
```

`test_net` needs the internet.  das2.org is down Sundays 19:00 to 19:30 US
Central.  `test_more` runs `test/das_cache_srv.py` on a loopback port, and
passes without running anything when python3 is missing.

To start over:

```bash
$ make clean       # Removes only das2C output
$ make distclean   # Removes CDF and SPICE libs as well
```


## 4. Documentation

```bash
$ make doc         # HTML from the header comments, in build./html
```

To check the header comments, run doxygen into a scratch directory and look
for warnings:

```bash
$ mkdir -p tmp/gendoc
$ (cat Doxyfile; echo "HTML_OUTPUT = tmp/gendoc/html"; \
   echo "LATEX_OUTPUT = tmp/gendoc/latex") | doxygen - > tmp/doxy.log 2>&1
$ grep -iE "warning|error:" tmp/doxy.log
```

Homebrew's doxygen is much newer than the 1.9 series the Doxyfile was
written for.  It reports a dozen Doxyfile tags as obsolete; those notices
are harmless.  Without graphviz every diagram fails with a `dot` error.


## 5. Install

```bash
$ make PREFIX=/usr/local install      # programs, schemas
$ make PREFIX=/usr/local dev_install  # adds libdas3.a, headers
```

`DESTDIR` is honored for staged installs.  The programs link fftw and openssl
from Homebrew dynamically, so keep those packages installed.  CSPICE and CDF
are linked statically.

To link your own programs against `libdas3.a` add the Homebrew library
directories to the link line:

```make
$(PREFIX)/lib/libdas3.a -L/opt/homebrew/opt/fftw/lib -L/opt/homebrew/opt/openssl@3/lib \
  -lfftw3 -lexpat -lssl -lcrypto -lz -lm -lpthread
```


## Building for older MacOS versions

clang targets the running MacOS version by default.  Set
`MACOSX_DEPLOYMENT_TARGET` in the environment to build for older ones, for
example when making Python wheels:

```bash
$ MACOSX_DEPLOYMENT_TARGET=11.0 make
```

Libraries linked into the result must have been built for the same or an
older target.  The linker warns when they were not.  That rules out:

* Homebrew's packages, which are built for the MacOS version they are
  installed on.  Build OpenSSL from source as below, and add `DFT=no` to
  leave out fftw.

* NAIF's CSPICE for Apple Silicon, which is built for MacOS 12.0.  Below
  that, add `SPICE=no`.


## Building OpenSSL from source

`OPENSSL=source` has the makefile download the OpenSSL source distribution,
check its sha256 sum, and build static libraries under `deps./openssl`.  The
programs then contain OpenSSL and run on Macs without Homebrew.  This is how
the das3py Python wheels are built:

```bash
$ MACOSX_DEPLOYMENT_TARGET=11.0 make SPICE=no DFT=no OPENSSL=source
```

This adds about 50 MB of download, and 20 to 40 seconds to a `make -j8` on an
M1.  `make distclean` removes it.  Run `make distclean` after changing
`MACOSX_DEPLOYMENT_TARGET`, since the OpenSSL and CDF builds aren't redone
for it otherwise.

OpenSSL's license is copied to `deps./openssl/LICENSE.txt`.  Packages that
contain these programs or `libdas3.a` linked this way should carry it.


## MacOS differences to keep in mind

Some command line tools on MacOS come from BSD rather than GNU and behave a
bit differently.  The test scripts and makefile account for these:

* `md5 -r` stands in for `md5sum`.  The makefile exports `MD5SUM`.
* `install` has no `-D` option, so install rules make directories first.
* `wc` pads its counts with leading spaces.
* `sed -i` requires an argument, use `sed -i ''` for in place edits.
