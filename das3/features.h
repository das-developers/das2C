/* Copyright (C) 2026 Chris Piker <chris-piker@uiowa.edu>
 *
 * This file is part of das2C, the Core Das C Library.
 *
 * das2C is free software; you can redistribute it and/or modify it under
 * the terms of the GNU Lesser General Public License version 2.1 as published
 * by the Free Software Foundation.
 *
 * das2C is distributed in the hope that it will be useful, but WITHOUT ANY
 * WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
 * FOR A PARTICULAR PURPOSE.  See the GNU Lesser General Public License for
 * more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * version 2.1 along with das2C; if not, see <http://www.gnu.org/licenses/>.
 */

/** @file features.h Which parts of das2C are built for each operating system
 *
 * One block of defaults per feature set, all with the same names in the same
 * order, so that the sets can be compared by eye.  Included by defs.h.
 *
 *  - DAS2C_NET  Sockets, TLS and the HTTP client: http.h, creds.h, catalog.h
 *  - DAS2C_DFT  Fourier transforms, needs the FFTW library: dft.h
 *
 * Every macro is always defined, as 0 or 1.  Test them with \#if, never with
 * \#ifdef which is true for both.
 *
 * A default gives way to a setting on the make command line, such as
 * `make DFT=no` or `make OS=wasm DFT=no`.  The defaults are what gets tested,
 * other combinations are yours to try.
 */

#ifndef _das_features_h_
#define _das_features_h_

/* To add a feature: give it a default in every block, an override test below
 * them, and a line in buildfiles/features.c.  The Linux and wasm builds have
 * -Wundef on, so a misspelled name or a missing include stops the compile
 * there instead of quietly turning the feature off.
 *
 * Overrides are not recorded in the installed headers: a program built
 * against a DFT=no library still sees DAS2C_DFT as 1 and finds out when it
 * links. */

/* wasm: JavaScript is the operating system.  It does the HTTP and hands over
   the bytes, see DasIO_feed() */
#if defined(__EMSCRIPTEN__)

#define DASOS_NET 0
#define DASOS_DFT 1

/* windows */
#elif defined(_WIN32)

#define DASOS_NET 1
#define DASOS_DFT 1

/* posix: Linux, MacOS, Solaris */
#else

#define DASOS_NET 1
#define DASOS_DFT 1

#endif

/* The command line wins, the operating system fills in the rest */

#ifndef DAS2C_NET
#define DAS2C_NET DASOS_NET
#endif

#ifndef DAS2C_DFT
#define DAS2C_DFT DASOS_DFT     /* FFTW is GPL, one reason to turn it off */
#endif

/* Only for what can't work, not for what is merely untested */

#if DAS2C_NET && defined(__EMSCRIPTEN__)
#error "wasm has no sockets, DAS2C_NET must be 0"
#endif

#endif /* _das_features_h_ */
