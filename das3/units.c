/* Copyright (C) 2004-2017 Chris Piker <chris-piker@uiowa.edu>
 *                         Jeremy Faden <jeremy-faden@uiowa.edu> 
 *
 * This file is part of das2C, the Core Das C Library.
 * 
 * Das2C is free software; you can redistribute it and/or modify it under
 * the terms of the GNU Lesser General Public License version 2.1 as published
 * by the Free Software Foundation.
 *
 * Das2C is distributed in the hope that it will be useful, but WITHOUT ANY
 * WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
 * FOR A PARTICULAR PURPOSE.  See the GNU Lesser General Public License for
 * more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * version 2.1 along with das2C; if not, see <http://www.gnu.org/licenses/>. 
 *
 *
 * The Unix time to calendar time converter _secs_to_dt was taken form 
 * __secs_to_tm which is Copyright © Rich Felker and used here under the
 * the standard MIT license.  Upstream code was read from:
 *
 *   http://git.musl-libc.org/cgit/musl/tree/src/time/__secs_to_tm.c?h=v0.9.15
 */

#define _POSIX_C_SOURCE 200112L
/* #define _XOPEN_SOURCE 500 */ /* Trying to get pthread_mutexattr_settype */

#include <pthread.h>
#include <stdio.h>
#include <inttypes.h>
#include <stdlib.h>
#include <math.h>
#ifdef _WIN32
#define strcasecmp _stricmp
#define strncasecmp _strnicmp
#else
#include <strings.h>
#endif
#include <stdarg.h>
#include <string.h>
#include <stdbool.h>
#include <ctype.h>
#include <assert.h>

#include "util.h"
#include "str.h"
#include "log.h"
#include "value.h"
#include "oper.h"

#include "tt2000.h"
#include "units.h"
#include "time.h"
#include "info_p.h"
#include "util_p.h"

/* Component limits for generic units */
#define _COMP_MAX_NAME  63
#define _COMP_MAX_EXP   19
#define _MAX_NUM_COMP   20

/* Every units string, parsed or built, fits in this many bytes including the
 * terminator.  Real units run about 20 characters, so this bounds all the
 * work buffers below; anything longer is rejected, not truncated. */
#define _UNITS_STR_SZ   128

/* Exponent numerators and denominators are held to this magnitude.  With
 * every input inside it, the exponent arithmetic below peaks near
 * 2 * 999 * 999, far from int overflow. */
#define _UNITS_MAX_POW  999

/* Room for the reason the parse helpers give when rejecting input */
#define _UNITS_PARSE_ERR_SZ 128

/* Units are user and data input, and input can always be bad.  Helpers that
 * meet bad input write why here and return failure; the public function that
 * took the input decides whether that is worth a daserrf().  The first
 * reason written wins, keeping the root cause.  Internal bugs still call
 * daserrf() on the spot and leave this empty, so an empty reason on a
 * failure means it was already reported. */
static void _units_err(char* sErr, const char* sFmt, ...) _das_fmt_check(2, 3);

static void _units_err(char* sErr, const char* sFmt, ...)
{
	if(sErr[0] != '\0') return;
	va_list ap;
	va_start(ap, sFmt);
	vsnprintf(sErr, _UNITS_PARSE_ERR_SZ, sFmt, ap);
	va_end(ap);
}


/* Time Point Units */
const char* DASUNITS_US2000 = "us2000";
const char* DASUNITS_MJ1958 = "mj1958";
const char* DASUNITS_T2000  = "t2000";
const char* DASUNITS_T1970  = "t1970";
const char* DASUNITS_NS1970 = "ns1970";
const char* DASUNITS_UTC    = "UTC";
const char* DASUNITS_TT2000 = "TT2000";
const char* DASUNITS_ET2000 = "ET2000";

/* Other common units */
const char* DASUNITS_SECONDS = "s";
const char* DASUNITS_HOURS = "hours";
const char* DASUNITS_DAYS  = "days";
const char* DASUNITS_MILLISECONDS = "ms";
const char* DASUNITS_MICROSECONDS = "μs";
const char* DASUNITS_NANOSECONDS = "ns";

const char* DASUNITS_DEGREES = "deg";

const char* DASUNITS_HERTZ = "Hz";
const char* DASUNITS_KILO_HERTZ = "kHz";
const char* DASUNITS_MEGA_HERTZ = "MHz";
const char* DASUNITS_GIGA_HERTZ = "GHz";
const char* DASUNITS_E_SPECDENS = "V**2 m**-2 Hz**-1";
const char* DASUNITS_B_SPECDENS = "nT**2 Hz**-1";

const char* DASUNITS_NT = "nT";

const char* DASUNITS_NUMBER_DENS = "cm**-3";

const char* DASUNITS_DB = "dB";

const char* DASUNITS_KM = "km";   /* Welcome to radar work! */

const char* DASUNITS_EV = "eV";   /* Welcome to particle work! */

const char* DASUNITS_DIMENSIONLESS = "";

/* Definitions for ad-hoc conversions, compare is case insensitive.  The
   spelled out degree is here as a name for "deg", factor 1: it is not an SI
   unit, so the SI name table does not have it, and streams do write it. */
#define NUM_ADHOC 10
static const char* g_sAdHocFrom[] = {
	"days", "day", "hours", "hour", "hr", "minutes", "minute", "min",
	"degrees", "degree"
};

static const char* g_sAdHocTo[] = {
	"s", "s", "s", "s", "s", "s", "s", "s",
	"deg", "deg"
};

static double g_rAdHocFactor[NUM_ADHOC] = {
	3600*24, 3600*24, 3600, 3600, 3600, 60, 60, 60,
	1, 1
};

/* Definitions for SI conversions */
#define NUM_SI_PREFIX 20
static const char* g_sSiPreSym[] = {
	"Y", "Z", "E", "P", "T", "G", "M", "k", "h", "da",
	"d", "c", "m", "μ", "n", "p", "f", "a", "z", "y"
};

static const char* g_sSiPreName[] = {
	"yotta", "zetta",   "exa",  "peta", "tera", 
	 "giga",  "mega",  "kilo", "hecto", "deca", 
	 "deci", "centi", "milli", "micro", "nano", 
	 "pico", "femto",  "atto", "zepto", "yocto"
};

static const int g_nSiPrePower[NUM_SI_PREFIX] = {
	 24,  21, 18,   15,  12, 
	  9,   6,  3,    2,   1,
	 -1,  -2, -3,   -6,  -9,
	-12, -15, -18, -21, -24
};

# define NUM_SI_NAME 31
/* WARNING! Order is VERY IMPORTANT here.  Long names that contain shorter
   names MUST come first, or algorithms looking to match the END of a string
	will match on the short name */
static const char* g_sSiName[] = {
	  "meter",      "gram",  "second",       "ampere", "kelvin",    "mole", 
	"candela", "steradian",  "radian",        "hertz", "newton",  "pascal",
	  "joule",      "watt", "coulomb", "electronvolt",   "volt",   "farad", 
	    "ohm",	 "siemens",   "weber",        "tesla",  "henry", "celsius",
	      "C",     "lumen",     "lux",    "becquerel",   "gray", "sievert",
	  "katal",
};

static const char* g_sSiSymbol[] = {
	  "m",  "g",   "s",   "A",  "K", "mol", 
	 "ca", "sr", "rad",  "Hz",  "N",  "Pa",
	  "J",  "W",   "C",  "eV",  "V",   "F",
	 "Ω",  "S",  "Wb",   "T",  "H", "°C",
	"°C", "lm",  "lx",  "Bq", "Gy",  "Sv",
	"kat",
};

/* ******************************************************************** */
/* Global units array initialization */

/* This is the global units array.  */

/* WARNING: Units are not necessarily stored in the most reduced form.  It is
 * first come, first serve, on defining the arrangement of components in a unit
 * string. */
#define NUM_UNITS 127
static const char* g_lUnits[NUM_UNITS+1] = {NULL};

static pthread_mutex_t g_mtxUnits;

bool das_units_init(const char* sProgName)
{
	pthread_mutexattr_t attr;
	pthread_mutexattr_init(&attr);
#ifndef NDEBUG
	pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_ERRORCHECK);
#endif
	if( pthread_mutex_init(&g_mtxUnits, &attr) != 0) return false;

	g_lUnits[0] = DASUNITS_US2000;
	g_lUnits[1] = DASUNITS_MJ1958;
	g_lUnits[2] = DASUNITS_T2000;
	g_lUnits[3] = DASUNITS_T1970;
	g_lUnits[4] = DASUNITS_NS1970;
	g_lUnits[5] = DASUNITS_UTC;
	g_lUnits[6] = DASUNITS_TT2000;
	g_lUnits[7] = DASUNITS_ET2000;
	g_lUnits[8] = DASUNITS_MILLISECONDS;
	g_lUnits[9] = DASUNITS_MICROSECONDS;
	g_lUnits[10] = DASUNITS_NANOSECONDS;
	g_lUnits[11] = DASUNITS_SECONDS;
	g_lUnits[12] = DASUNITS_HOURS;
	g_lUnits[13] = DASUNITS_DAYS;
	g_lUnits[14] = DASUNITS_HERTZ;
	g_lUnits[15] = DASUNITS_KILO_HERTZ;
	g_lUnits[16] = DASUNITS_MEGA_HERTZ;
	g_lUnits[17] = DASUNITS_E_SPECDENS;
	g_lUnits[18] = DASUNITS_B_SPECDENS;
	g_lUnits[19] = DASUNITS_NT;
	g_lUnits[20] = DASUNITS_NUMBER_DENS;
	g_lUnits[21] = DASUNITS_DB;
	g_lUnits[22] = DASUNITS_KM;
	g_lUnits[23] = DASUNITS_EV;
	g_lUnits[24] = DASUNITS_DIMENSIONLESS;
	g_lUnits[25] = DASUNITS_DEGREES;
	g_lUnits[26] = NULL;
		
	return true;
}

static int _Units_getUnique(const char* string, char* sErr)
{
	int i = 0;
	for(i = 0; g_lUnits[i] != NULL && i < NUM_UNITS; i++)
		if(strcmp(string, g_lUnits[i]) == 0) return i;
	
	/* Get the global units lock */
	pthread_mutex_lock(&g_mtxUnits);
	
	/* Now check a second time, units could have been added while we
	 * were waiting */
	for(i = 0; g_lUnits[i] != NULL && i < NUM_UNITS; i++){
		if(strcmp(string, g_lUnits[i]) == 0){ 
			pthread_mutex_unlock(&g_mtxUnits);
			return i;
		}
	}
	
	if(i < NUM_UNITS - 1){
		/* Not free'ed for life of program and we don't care */
		size_t uLen = strlen(string);
		char* sHeap = (char*)calloc(uLen + 1, sizeof(char));
		if(sHeap == NULL){
			pthread_mutex_unlock(&g_mtxUnits);
			daserrf(DASERR_UNITS, "Couldn't allocate %zu bytes for units", uLen + 1);
			return -1*DASERR_UNITS;
		}
		memcpy(sHeap, string, uLen);
		g_lUnits[i] = sHeap;
		pthread_mutex_unlock(&g_mtxUnits);
		return i;
	}
	
	pthread_mutex_unlock(&g_mtxUnits);
	_units_err(sErr, "out of space, only %d different units are supported in "
	           "a single program", NUM_UNITS - 1);
	return -1*DASERR_UNITS;
}

/* ********************************************************************* */

/* Unfortunately this is just an enumeration of know interval types */
DasUnits DasUnits_toInterval(DasUnits unit){
	if(unit == DASUNITS_US2000) return DASUNITS_MICROSECONDS;
	if(unit == DASUNITS_MJ1958) return DASUNITS_DAYS;
	if(unit == DASUNITS_T2000) return DASUNITS_SECONDS;
	if(unit == DASUNITS_T1970) return DASUNITS_SECONDS;
	if(unit == DASUNITS_NS1970) return DASUNITS_NANOSECONDS;
	if(unit == DASUNITS_UTC) return DASUNITS_SECONDS;
	if(unit == DASUNITS_TT2000) return DASUNITS_NANOSECONDS;
	if(unit == DASUNITS_ET2000) return DASUNITS_SECONDS;
	return unit;
}

/** Determine if a unit is a time point on a calendar epoch
 *
 * True for the time point units: DASUNITS_US2000, DASUNITS_MJ1958, DASUNITS_T2000,
 * DASUNITS_T1970, DASUNITS_NS1970, DASUNITS_UTC, DASUNITS_TT2000 and DASUNITS_ET2000.
 * These ones need DasUnits_toInterval() calls. 
 * Matches DasUnits_isTimePoint() for now because , the two may diverge.
 */
static bool Units_isPoint(DasUnits unit){
	return (
		(unit == DASUNITS_US2000) || (unit == DASUNITS_MJ1958) || (unit == DASUNITS_T2000) ||
		(unit == DASUNITS_T1970) || (unit == DASUNITS_NS1970) || (unit == DASUNITS_UTC) ||
		(unit == DASUNITS_TT2000) || (unit == DASUNITS_ET2000)
	);
}

/* Happens to be identical to Units_isPoint for now, will likely diverge
 * in the future. */
bool DasUnits_isTimePoint(DasUnits unit){
	return (unit == DASUNITS_US2000) || (unit == DASUNITS_MJ1958) || 
			 (unit == DASUNITS_T2000)  || (unit == DASUNITS_T1970) || 
			 (unit == DASUNITS_NS1970) || (unit == DASUNITS_UTC) ||
	       (unit == DASUNITS_TT2000) || (unit == DASUNITS_ET2000);
}

/* ************************************************************************* */
/* ************************************************************************* */
/* A generic unit string parser, breaks items down into base units with powers
 * 
 * This is an overly lenient parser handles stuff like... 
 * 
 *     thing_a**-1 thing_b thing_c^+2 / thing_d**2     
 *
 * Since all the special values are 7-bit ASCII characters, this code is UTF-8 
 * safe (thanks New Jersey napkin boys!)
 * 
 * legal component terminators are space, null, '/' sign  
 * legal name terminators are above and '*' or '^' 
 * legal power sign terminators are '-' '+' or a digit
 * legal exponent terminators are component terminators only
 * legal / terminator is itself
 * legal space terminator is null or non punctuation or non numbers
 * 
 * The state machine itself is flat and knows nothing of parenthesis.  Groups
 * such as (V/m)^2 are peeled off by a layer in front of it, see
 * _Units_grpToComponents().  Anything fancier than that and it's time to
 * chuck this ad-hoc code and use a real lexer -cwp
 */

/* Note on arrays of base units.  */
struct base_unit{
	char sName[_COMP_MAX_NAME+1];
	char sExp[_COMP_MAX_EXP+1];
	int nExpNum;
	int nExpDenom;
	int nSortPref;   /* Lower numbered items prefer to sort earlier in */
	                 /* in output strings, used by multiply to somewhat */
						  /* preserve order */
};

/* Is this needed?  I think C equality would handle item by item struct copies */
static void _Units_compCopy(struct base_unit* pDest, const struct base_unit* pSrc)
{
	memset(pDest, 0, sizeof(struct base_unit));
	strncpy(pDest->sName, pSrc->sName, _COMP_MAX_NAME);
	strncpy(pDest->sExp, pSrc->sExp, _COMP_MAX_EXP);
	pDest->nExpNum = pSrc->nExpNum;
	pDest->nExpDenom = pSrc->nExpDenom;
	pDest->nSortPref = pSrc->nSortPref;
}

/* Copy component array */
static int _Units_copy(
	struct base_unit* pDest, const struct base_unit* pSrc, int nComp
){
	for(int i = 0; i < nComp; ++i) _Units_compCopy(pDest + i, pSrc + i);
	return nComp;
}

/* See if two component arrays are trivially equal, does not reorder look
 * for equivalent strings or any other jazz, ignores sort preference field */
static bool _Units_reducedEqual(
	const struct base_unit* pA, const struct base_unit* pB, int nComp
){
	for(int i = 0; i < nComp; ++i){
		if(pA->nExpNum != pB->nExpNum) return false;
		if(pA->nExpDenom != pB->nExpDenom) return false;
		if(strcmp(pA->sName, pB->sName) != 0) return false;
		++pA;
		++pB;
	}
	return true;
}

#define _STATE_INVALID 0
#define _STATE_NAME    1
#define _STATE_SEP     2
#define _STATE_EXOP    3
#define _STATE_EXP     4

/* These are just handled as part of the name for canonical unit string 
 * purposes, but for printing labels subscripts are detected.  That way
 * R_J looks the way you want it to. */
#define _STATE_SUBOP   5  
#define _STATE_SUB     6

static bool _Units_isSepByte(char c, char n){
	if( c == '\0') return true;           /* True if end of string */
	if(isspace(c)) return true;           /* True if whitespace */
	return (c == '/')&&(! isdigit(n)); /* not true if in an exponent like r^1/2 */
}

static bool _Units_isNameByte(char c, char n){
	if( ((c>>7)&0x1) == 0 ) 
		return ( isalpha(c) || ( c == '%') );   /* True if a ASCII 7-bit letter or % */
	if( ((c>>6)&0x3) == 0x2 ) return true;     /* True if UTF-8 continuation byte */
	
	/* True if UTF-8 start byte and next byte is a continuation byte */
	if( ( ((c>>6)&0x3) == 0x3 ) && ( ((n>>6)&0x3) == 0x2 ) ) return true;

	return false;
}

static bool _Units_setNameByte(
	char* sErr, struct base_unit* pComp, int iName, char c
){
	if(iName >= _COMP_MAX_NAME){
		_units_err(sErr, "a component name is longer than %d bytes", _COMP_MAX_NAME);
		return false;
	}
	pComp->sName[iName] = c;
	return true;
}

static bool _Units_isOpByte(char c, char n){ return (c == '*')||(c == '^'); }

static bool _Units_isExpByte(char c, char n){
	return isdigit(c) || (c=='+') || (c=='-') || ((c=='/')&&(isdigit(n)));
}

static bool _Units_setExpByte(
	char* sErr, struct base_unit* pComp, int iPower, char c
){
	if(iPower >= _COMP_MAX_EXP){
		_units_err(sErr, "an exponent is longer than %d bytes", _COMP_MAX_EXP);
		return false;
	}
	pComp->sExp[iPower] = c;
	return true;
}

static int _gcd(int a, int b)  /* Get greatest common divisor */
{
	if(a < 0) a *= -1;
	if(b < 0) b *= -1;

	/* Euclid by remainders.  The subtraction form takes about a/b steps,
	 * which input like m**999/2 can make large. */
	int t;
	while(b != 0){ t = a % b; a = b; b = t; }
	return a;
}

/* All exponent arithmetic stays far from int overflow so long as every
 * input is within _UNITS_MAX_POW, so check after each operation */
static bool _Units_powInRange(const struct base_unit* pBase, char* sErr)
{
	if((pBase->nExpNum >= -_UNITS_MAX_POW)&&(pBase->nExpNum <= _UNITS_MAX_POW)&&
	   (pBase->nExpDenom <= _UNITS_MAX_POW))
		return true;
	_units_err(sErr, "the exponent of '%s' is beyond +/-%d", pBase->sName,
	           _UNITS_MAX_POW);
	return false;
}

static void _Units_reduceExp(struct base_unit* pBase){
	int nNum, nDenom, nGcd;
	
	nNum = pBase->nExpNum;
	nDenom = pBase->nExpDenom;
	
	/* Check signs, negative denominators are not allowed */
	if(pBase->nExpDenom < 1){
		daserrf(15, "Illegal denominator in exponent for '%s**%d/%d'",
		           pBase->sName, pBase->nExpNum, pBase->nExpDenom);
		return;
	}
	
	/* Simple reduction, denominator evenly divides numerator */
	if(nNum % nDenom == 0){ 
		nNum = nNum / nDenom;
		nDenom = 1;
	}
	else{
		/* More complex reduction, look for a common divisor > 1 */
		nGcd = _gcd(nNum, nDenom);
		
		nNum /= nGcd;  nDenom /= nGcd;
		
		if(nNum < 0 && nDenom < 0){	nNum *= -1;  nDenom *= -1; }
	}
	
	pBase->nExpNum = nNum;
	pBase->nExpDenom = nDenom;
}

static bool _Units_finishComp(char* sErr, struct base_unit* pComp, int nPwrFlip)
{
	pComp->nExpNum = nPwrFlip;
	pComp->nExpDenom = 1;
	if(strlen(pComp->sExp) == 0) return true;
	
	/* Exponents have the following format:  [+ | -] 12345 [ / 12345 ]  */	
	char* pDiv = NULL;
	bool bOkay = true;
	if( (pDiv = strchr(pComp->sExp, '/')) != NULL){
		*pDiv = '\0';
		if( (bOkay=dasstr_toBaseInt(pComp->sExp, 10, &(pComp->nExpNum))) )
			bOkay = dasstr_toBaseInt(pDiv + 1, 10, &(pComp->nExpDenom));
		*pDiv = '/';
		if(bOkay) bOkay = pComp->nExpDenom >= 1;
	}
	else{
		bOkay = dasstr_toBaseInt(pComp->sExp, 10, &(pComp->nExpNum));
	}

	if(! bOkay){
		_units_err(sErr, "bad exponent '%s' for '%s'", pComp->sExp, pComp->sName);
		return false;
	}
	if(! _Units_powInRange(pComp, sErr)) return false;

	pComp->nExpNum *= nPwrFlip;
	
	_Units_reduceExp(pComp);
	
	return true;
}

/* ************************************************************************* */
/* These Component Sorting Rules: 
 *
 * 1. All positive powers always proceed all negative powers.
 *
 * 2. Higher preference goes first, lower preference last
 *	
 * 3. Higher exponents go first, higher go last 
 *    (i.e.:  a**2 proceeds b**1  but  a**-1 proceeds b**-2 )
 *
 * 4. Use locale's collating sequence 
 */
static int _Units_positiveFirst(const void* vpUnit1, const void* vpUnit2)
{
	struct base_unit* pUnit1 = (struct base_unit*) vpUnit1;
	struct base_unit* pUnit2 = (struct base_unit*) vpUnit2;
	
	
	double rExp1 = ((double)pUnit1->nExpNum) / pUnit1->nExpDenom;
	double rExp2 = ((double)pUnit2->nExpNum) / pUnit2->nExpDenom;
	
	/* 1. Positive first */
	if((rExp1 > 0)&&(rExp2 < 0)) return -1;  
	if((rExp1 < 0)&&(rExp2 > 0)) return 1;
	
	/* 2. Higher preference goes first */
	if(pUnit1->nSortPref > pUnit2->nSortPref) return -1;
	if(pUnit1->nSortPref < pUnit2->nSortPref) return 1;
	
	/* 3. Higher exponents go first (or last if you think in absolute val 
	      terms) */
	if(rExp1 > rExp2) return -1;
	if(rExp1 < rExp2) return 1;
	
	/* 4. Just use strcmp for stability at least, this make capital letters
	      go first is the C locale (don't know about UTF-8) */
	return strcmp(pUnit1->sName, pUnit2->sName);
}

/* ************************************************************************* */
/* These Component Sorting Rules: 
 *
 * 1. Use locale's collating sequence (puts names together)
 * 
 * 2. higher powers always proceed lower powers.
 *
 * 3. Higher preference goes first, lower preference last
 * 	
 */
static int _Units_adjacentNames(const void* vpUnit1, const void* vpUnit2)
{
	struct base_unit* pUnit1 = (struct base_unit*) vpUnit1;
	struct base_unit* pUnit2 = (struct base_unit*) vpUnit2;

	int nRet = strcmp(pUnit1->sName, pUnit2->sName);
	if(nRet != 0) return nRet;
	
	double rExp1 = ((double)pUnit1->nExpNum) / pUnit1->nExpDenom;
	double rExp2 = ((double)pUnit2->nExpNum) / pUnit2->nExpDenom;
	
	/* Higher powers go first */
	if(rExp1 > rExp2) return -1;
	if(rExp1 < rExp2) return 1;
	
	/* 2. Higher preference goes first */
	if(pUnit1->nSortPref > pUnit2->nSortPref) return -1;
	if(pUnit1->nSortPref < pUnit2->nSortPref) return 1;
	
	return 0;	
}
/* ************************************************************************** */
/* Returns the number of components successfully parsed, or -1 on an error */
/* 
 * Components are produced in the order they are decoded.  The decoder below
 * runs as state machine where certain state transitions trigger saving off
 * information.
 * 
 * Before the state machine is run, the units string is copied over and extra
 * spaces are eliminated
 * 
 * The States are:
 * 
 * SEP -> SEP
 *     -> NAME -> NAME
 *             -> SEP
 *             -> EXOP -> EXOP
 *                     -> EXP -> EXP
 *                            -> SEP
 * 
 * Transitions that record values are:
 * 
 *  NAME or EXP -> SEP
 *    Take the saved component name and exponent string and finalize it, starting
 *		a new component.
 *
 * pFlip carries the "a '/' has been seen" state in and out, 1 before and -1
 * after, so that a string cut into runs at its parenthesis parses the same as
 * one that wasn't.  nOff is where sUnits starts in the string the caller was
 * given, for error messages.
 */

static int _Units_flatToComponents(
	const char* sUnits, struct base_unit* pComp, int nMaxComp, char* sErr,
	int* pFlip, int nOff
){

	memset(pComp, 0, sizeof(struct base_unit));

	if(sUnits == NULL){
		_units_err(sErr, "no units string");
		return -1;
	}
	size_t uLen = strlen(sUnits);
	if(uLen >= _UNITS_STR_SZ){
		_units_err(sErr, "longer than %d bytes", _UNITS_STR_SZ - 1);
		return -1;
	}

	/* Smoosh stage.  Get rid of unneeded spaces.  aSrc maps each kept byte
	 * back to where it was in sUnits so errors point at what the caller wrote.
	 * The extra byte keeps the parser's look-ahead in bounds when it sits on
	 * the terminator. */
	char sBuf[_UNITS_STR_SZ + 1] = {'\0'};
	int aSrc[_UNITS_STR_SZ];
	int nKept = 0;
	size_t u;
	for(u = 0; u < uLen; ++u){
		/* Drop spaces that occur before anything but a name byte.  If it's not
		 * in the string "/()^*+-0123456789", consider it a name byte.  The
		 * terminator is in that string as far as strchr() is concerned, so
		 * trailing spaces go too. */
		if((! isspace((unsigned char)sUnits[u])) ||
		   (strchr("/()^*+-0123456789", sUnits[u+1]) == NULL)){
			aSrc[nKept] = (int)u;
			sBuf[nKept] = sUnits[u];
			++nKept;
		}
	}
	aSrc[nKept] = (int)uLen;

	const char* pRead = NULL;
	const char* pAhead = NULL;

	int i,j;
	for(i = 0; i < nMaxComp; ++i){
		pComp[i].nExpNum = 1; pComp[i].nExpDenom = 1;
		for(j = 0; j < _COMP_MAX_NAME; ++j) pComp[i].sName[j] = '\0';
		for(j = 0; j < _COMP_MAX_EXP; ++j) pComp[i].sExp[j] = '\0';
		pComp[i].nSortPref = 0;
	}
	
	pRead = sBuf;         /* Switch the read pointers to the smooshed string */
	pAhead = sBuf + 1;
	int iComp = 0, iName = 0, iPower = 0;
	int nOldState = _STATE_SEP;
	int nCurState = _STATE_INVALID;
	int nPwrFlip = *pFlip;
	bool bError = true;

	do{
		/* 1. Determine the current parsing state based off the next character
		 *    assume state is unchanged unless proven otherwise */
		bError = false;
		nCurState = nOldState;
		
		switch(nOldState){	
		case _STATE_SEP:
			if(! _Units_isSepByte(*pRead, *pAhead)){
				if( _Units_isNameByte(*pRead, *pAhead)) nCurState = _STATE_NAME;
				else bError = true;
			}
			break;
			
		case _STATE_NAME:
			if(! _Units_isNameByte(*pRead, *pAhead)){
				if(_Units_isSepByte(*pRead, *pAhead)){ nCurState = _STATE_SEP; }
				else{
					if(_Units_isOpByte(*pRead, *pAhead)) nCurState = _STATE_EXOP;
					else bError = true;
				}
			}
			break;
			
		case _STATE_EXOP:
			if(! _Units_isOpByte(*pRead, *pAhead)){
				if( _Units_isExpByte(*pRead, *pAhead)) nCurState = _STATE_EXP; 
				else bError = true;
			}
			break;
		
		case _STATE_EXP:
			if(! _Units_isExpByte(*pRead, *pAhead)){
				if( _Units_isSepByte(*pRead, *pAhead)) nCurState = _STATE_SEP;
				else bError = true;
			}
			break;
			
		default: /* Byte was not consumed */ break;
		}
		
		if(bError){
			int iByte = aSrc[pRead - sBuf] + 1 + nOff;
			if(*pRead == '\0')
				_units_err(sErr, "ends after the exponent operator");
			else if(isprint((unsigned char)*pRead))
				_units_err(sErr, "unexpected '%c' at byte %d", *pRead, iByte);
			else
				_units_err(sErr, "unexpected byte 0x%02X at byte %d",
				           (unsigned int)(unsigned char)*pRead, iByte);
			return -1;
		}

		/* 2. On transition from Name or Exponent to Separator, finalize the old
		 *    component. */
		if((nCurState == _STATE_SEP) &&
			((nOldState == _STATE_NAME)||(nOldState == _STATE_EXP))){
			if(! _Units_finishComp(sErr, pComp + iComp, nPwrFlip)) return -1;
			
			/* x**0 is 1.  Take it on input but keep it out of every result */
			if(pComp[iComp].nExpNum == 0){
				daslog_debugf("Ignoring '%s**0' in units string '%s'",
					pComp[iComp].sName, sUnits);
				memset(pComp + iComp, 0, sizeof(struct base_unit));
				pComp[iComp].nExpNum = 1; pComp[iComp].nExpDenom = 1;
			}
			else{
				++iComp;
			}
			iName = 0; iPower = 0;
		}
		
		/* 3. If we hit the END separator, quit reading */
		if(*pRead == '\0' ) break;
		
		/* 4. Eat the byte as part of the current state */
		switch(nCurState){
		case _STATE_SEP: 
			/* '/' can be buried in separator tokens, these flip the exp sign */
			/* The exponent can only flip once */
			if((*pRead == '/')&&(nPwrFlip == 1)) nPwrFlip = -1;
			break;
		case _STATE_NAME:
			if(iComp >= nMaxComp){
				_units_err(sErr, "more than %d components", nMaxComp);
				return -1;
			}
			if(! _Units_setNameByte(sErr, pComp + iComp, iName, *pRead)) return -1;
			++iName;
			break;
		case _STATE_EXOP: 
			break;
		case _STATE_EXP:
			if(iComp >= nMaxComp){
				_units_err(sErr, "more than %d components", nMaxComp);
				return -1;
			}
			if(! _Units_setExpByte(sErr, pComp + iComp, iPower, *pRead)) return -1;
			++iPower;
			break;
		default:
			daserrf(15, "Broken assumption, code fix required"); 
			return -1;
		}
				 
		nOldState = nCurState;
		++pRead;
		++pAhead;

	} while( true );

	*pFlip = nPwrFlip;
	return iComp;
}

/* ************************************************************************** */
/* Parenthesized groups
 *
 * Groups are peeled off here and the runs between them handed to the flat
 * parser above.  A group may carry an exponent, as in (V/m)^2, and a '/'
 * inside one stops at its closing parenthesis.  Outside a group the flat rule
 * holds: after the first '/' everything that follows is in the denominator,
 * groups included, so kg/(m s) and kg/m s are the same thing.
 *
 * sqrt(X) is read as (X)^1/2.  It is the only function taken, and only
 * because noise floors are so often written nT/sqrt(Hz).
 */
#define _UNITS_MAX_NEST 4

static bool _Units_append(
	struct base_unit* pComp, int* pLen, int nMaxComp, const struct base_unit* pAdd,
	int nAdd, char* sErr
){
	if(*pLen + nAdd > nMaxComp){
		_units_err(sErr, "more than %d components", nMaxComp);
		return false;
	}
	*pLen += _Units_copy(pComp + *pLen, pAdd, nAdd);
	return true;
}

static int _Units_grpToComponents(
	const char* sUnits, struct base_unit* pComp, int nMaxComp, char* sErr,
	int nOff, int nDepth
){
	size_t uLen = strlen(sUnits);     /* Caller made sure it fits in sSub */
	char sSub[_UNITS_STR_SZ] = {'\0'};
	struct base_unit aSub[_MAX_NUM_COMP];
	int nComp = 0, nSub = 0, nFlip = 1;
	size_t u = 0;

	while(u < uLen){

		/* 1. The flat run up to the next group, if there is one */
		size_t uOpen = u;
		while((uOpen < uLen)&&(sUnits[uOpen] != '(')){
			if(sUnits[uOpen] == ')'){
				_units_err(sErr, "unmatched ')' at byte %d", nOff + (int)uOpen + 1);
				return -1;
			}
			++uOpen;
		}

		size_t uRun = uOpen - u;
		bool bSqrt = false;
		if((uOpen < uLen)&&(uRun >= 4)&&(strncmp(sUnits + uOpen - 4, "sqrt", 4) == 0)&&
		   ((uRun == 4)||(! _Units_isNameByte(sUnits[uOpen - 5], sUnits[uOpen - 4])))){
			bSqrt = true;
			uRun -= 4;
		}

		if(uRun > 0){
			memcpy(sSub, sUnits + u, uRun);
			sSub[uRun] = '\0';
			nSub = _Units_flatToComponents(sSub, aSub, _MAX_NUM_COMP, sErr, &nFlip, nOff + (int)u);
			if(nSub < 0) return -1;
			if(! _Units_append(pComp, &nComp, nMaxComp, aSub, nSub, sErr)) return -1;
		}
		if(uOpen == uLen) break;

		/* 2. The extent of the group */
		size_t uClose = uOpen + 1;
		int nOpen = 1;
		for(; uClose < uLen; ++uClose){
			if(sUnits[uClose] == '(') ++nOpen;
			else if((sUnits[uClose] == ')')&&(--nOpen == 0)) break;
		}
		if(uClose == uLen){
			_units_err(sErr, "unmatched '(' at byte %d", nOff + (int)uOpen + 1);
			return -1;
		}
		if(nDepth >= _UNITS_MAX_NEST){
			_units_err(sErr, "parentheses nested more than %d deep", _UNITS_MAX_NEST);
			return -1;
		}

		/* 3. Its exponent, held in a component so the usual checks apply */
		struct base_unit grp;
		memset(&grp, 0, sizeof(struct base_unit));
		strcpy(grp.sName, "(...)");

		size_t uNext = uClose + 1;
		size_t uOp = 0;
		if(sUnits[uNext] == '^') uOp = 1;
		else if((sUnits[uNext] == '*')&&(sUnits[uNext + 1] == '*')) uOp = 2;

		if(uOp > 0){
			uNext += uOp;
			int iPower = 0;
			while((sUnits[uNext] != '\0')&&
			      _Units_isExpByte(sUnits[uNext], sUnits[uNext + 1])){
				if(! _Units_setExpByte(sErr, &grp, iPower, sUnits[uNext])) return -1;
				++iPower;
				++uNext;
			}
			if(iPower == 0){
				_units_err(sErr, "no exponent after the operator at byte %d",
				           nOff + (int)uNext);
				return -1;
			}
		}
		if(! _Units_finishComp(sErr, &grp, 1)) return -1;
		if(bSqrt){
			grp.nExpDenom *= 2;
			_Units_reduceExp(&grp);
		}

		/* 4. The inside, then spread the exponent over what was found.  Both
		 *    factors are within _UNITS_MAX_POW so the products can't overflow. */
		memcpy(sSub, sUnits + uOpen + 1, uClose - uOpen - 1);
		sSub[uClose - uOpen - 1] = '\0';
		nSub = _Units_grpToComponents(
			sSub, aSub, _MAX_NUM_COMP, sErr, nOff + (int)uOpen + 1, nDepth + 1
		);
		if(nSub < 0) return -1;

		for(int i = 0; i < nSub; ++i){
			aSub[i].nExpNum *= grp.nExpNum * nFlip;
			aSub[i].nExpDenom *= grp.nExpDenom;
			if(! _Units_powInRange(aSub + i, sErr)) return -1;
			_Units_reduceExp(aSub + i);
		}
		if(grp.nExpNum == 0) nSub = 0;      /* (anything)**0 is 1 */

		if(! _Units_append(pComp, &nComp, nMaxComp, aSub, nSub, sErr)) return -1;
		u = uNext;
	}

	return nComp;
}

static int _Units_strToComponents(
	const char* sUnits, struct base_unit* pComp, int nMaxComp, char* sErr
){
	if(sUnits == NULL){
		_units_err(sErr, "no units string");
		return -1;
	}

	/* Every registered units string takes this path, groups only ever come
	 * from outside */
	if(strpbrk(sUnits, "()") == NULL){
		int nFlip = 1;
		return _Units_flatToComponents(sUnits, pComp, nMaxComp, sErr, &nFlip, 0);
	}

	if(strlen(sUnits) >= _UNITS_STR_SZ){
		_units_err(sErr, "longer than %d bytes", _UNITS_STR_SZ - 1);
		return -1;
	}
	return _Units_grpToComponents(sUnits, pComp, nMaxComp, sErr, 0, 0);
}

/* Print a single base unit and it's power to a string buffer, returns number
 * of bytes (not characters) written, or -1 if that plus the terminator would
 * not fit in nLen bytes.  Only computed units (products, powers) can get
 * that long, parsed ones are already held under _UNITS_STR_SZ. */
static int _Units_prnComp(char* pOut, const struct base_unit* pBase, int nLen)
{
	if(nLen < 1) return -1;
	if(pBase->nExpDenom < 1) return -1;   /* Can't have negative denominators */

	int nWrote;
	if((pBase->nExpNum == 1)&&(pBase->nExpDenom == 1))
		nWrote = snprintf(pOut, nLen, "%s", pBase->sName);
	else if(pBase->nExpDenom == 1)
		nWrote = snprintf(pOut, nLen, "%s**%d", pBase->sName, pBase->nExpNum);
	else
		nWrote = snprintf(pOut, nLen, "%s**%d/%d", pBase->sName,
		                  pBase->nExpNum, pBase->nExpDenom);

	/* snprintf reports the length it wanted, not what it wrote */
	if((nWrote < 0)||(nWrote >= nLen)) return -1;
	return nWrote;
}

/* Function prints units in the order they are defined !
   The return is the index in to the global static units array, negative values
   are an error.
*/
static int _Units_fromCompAry(struct base_unit* pComp, int nComp, char* sErr){

	char sBuf[_UNITS_STR_SZ] = {'\0'};
	int nLen = _UNITS_STR_SZ;  /* bytes left, counting the terminator */
	int i, nOffset = 0, nWrote = 0;
	for(i = 0; i<nComp; ++i){

		/* Space before all but the first, still leaving the terminator room */
		if(i > 0){
			if(nLen < 2){ nWrote = -1; break; }
			sBuf[nOffset] = ' ';  ++nOffset; --nLen;
		}

		if( (nWrote = _Units_prnComp(sBuf + nOffset, pComp+i, nLen)) < 0) break;
		nOffset += nWrote;
		nLen -= nWrote;
	}

	if(nWrote < 0){
		_units_err(sErr, "the result is longer than %d bytes", _UNITS_STR_SZ - 1);
		return -1* DASERR_UNITS;
	}

	return _Units_getUnique(sBuf, sErr);
}

/* End general unit parser */


/* ************************************************************************** */
/* ************************************************************************** */
/* Unit Math Operations */

DasUnits DasUnits_invert(DasUnits unit) {
	
	if(unit == DASUNITS_DIMENSIONLESS) return DASUNITS_DIMENSIONLESS;
	
	if( Units_isPoint(unit) ){
		
		daserrf(15, "Units '%s' are an offset from an epoch, these are not"
		           " invertible.  Use Unit_interval() to get an invertible"
		           " unit type first.", unit);
		return NULL;
	}
	
	if(unit == DASUNITS_SECONDS) return DASUNITS_HERTZ;
	if(unit == DASUNITS_MILLISECONDS) return DASUNITS_KILO_HERTZ; 
	if(unit == DASUNITS_MICROSECONDS) return DASUNITS_MEGA_HERTZ;
	if(unit == DASUNITS_NANOSECONDS) return DASUNITS_GIGA_HERTZ;

	if(unit == DASUNITS_HERTZ) return DASUNITS_SECONDS;
	if(unit == DASUNITS_KILO_HERTZ) return DASUNITS_MILLISECONDS;
	if(unit == DASUNITS_MEGA_HERTZ) return DASUNITS_MICROSECONDS;
	if(unit == DASUNITS_GIGA_HERTZ) return DASUNITS_NANOSECONDS;
	
	/* Okay, the rest use the general invert function */
	struct base_unit aComp[_MAX_NUM_COMP];
	char sErr[_UNITS_PARSE_ERR_SZ] = {'\0'};

	int i;
	int nComp = _Units_strToComponents(unit, aComp, _MAX_NUM_COMP, sErr);
	if(nComp < 0) goto INVERT_ERR;

	/* Now invert and resort */
	for(i = 0; i<nComp; ++i) aComp[i].nExpNum *= -1;

	qsort(aComp, nComp, sizeof(struct base_unit), _Units_positiveFirst);

	int iUnit = _Units_fromCompAry(aComp, nComp, sErr);
	if(iUnit >= 0) return g_lUnits[iUnit];

INVERT_ERR:
	if(sErr[0] != '\0')
		daserrf(DASERR_UNITS, "Can't invert units '%s', %s", unit, sErr);
	return NULL;
}

static bool _Units_accumPowers(
	struct base_unit* pBase, const struct base_unit* pAdd, char* sErr
){
	/* Use Identity:   a/x + b/y  = (ay + bx) / xy   */

	pBase->nExpNum = (pBase->nExpNum * pAdd->nExpDenom) +
			              (pAdd->nExpNum * pBase->nExpDenom);

	pBase->nExpDenom = pBase->nExpDenom * pAdd->nExpDenom;

	/* Note, sort order is sticky */
	if(pAdd->nSortPref > pBase->nSortPref) pBase->nSortPref = pAdd->nSortPref;

	_Units_reduceExp(pBase);
	return _Units_powInRange(pBase, sErr);
}

DasUnits DasUnits_mul(DasUnits ut1, DasUnits ut2)
{
	/* Dimensionless stuff reduces to trivial operations*/
	if(ut1 == DASUNITS_DIMENSIONLESS) return ut2;
	if(ut2 == DASUNITS_DIMENSIONLESS) return ut1;

	/* A failed operation upstream, DasUnits_div() passing on a failed
	   DasUnits_pow() for example, already said why */
	if((ut1 == NULL)||(ut2 == NULL)) return NULL;

	int i = 0;
	const char* ut[2] = {ut1, ut2};
	for(i = 0; i < 2; ++i){
		if( Units_isPoint(ut[i]) ){
			daserrf(15, "Units '%s' are an offset from an epoch, these are not"
			           " usable in algebraic operations.  Use Unit_interval() to get "
					     "an invertible unit type first.", ut[i]);
			return NULL;
		}
	}
	
	/* Do a general units square */
	struct base_unit comp1[_MAX_NUM_COMP] = { {{'\0'}, {'\0'}, 0, 0, 0} };
	struct base_unit comp2[_MAX_NUM_COMP] = { {{'\0'}, {'\0'}, 0, 0, 0} }; 
	struct base_unit comp3[_MAX_NUM_COMP] = { {{'\0'}, {'\0'}, 0, 0, 0} };
	char sErr[_UNITS_PARSE_ERR_SZ] = {'\0'};
	int len1, len2, len3 = 0;
	if( (len1=_Units_strToComponents(ut1,comp1,_MAX_NUM_COMP, sErr)) < 0) goto MULTIPLY_ERR;
	if( (len2=_Units_strToComponents(ut2,comp2,_MAX_NUM_COMP, sErr)) < 0) goto MULTIPLY_ERR;

	if(len1 + len2 > _MAX_NUM_COMP){
		_units_err(sErr, "the result has more than %d components", _MAX_NUM_COMP);
		goto MULTIPLY_ERR;
	}
	
	/* Set a sort order for ut1 items that scoots them to the left, this */
	/* helps to make units come out closer to the way the programmer intended */
	int i1 = 0;
	for(i1 = 0; i1 < len1; ++i1) comp1[i1].nSortPref = 1;

	/* Combine components */
	bool bAdd = false;

	int i2 = 0, i3 = 0;
	for(i1 = 0; i1 < len1; ++i1){

		/* If component is already in the output, just accumulate powers */
		bAdd = true;
		for(i3 = 0; i3 < len3; ++i3){
			if(strcmp(comp1[i1].sName, comp3[i3].sName) == 0){
				if(! _Units_accumPowers(comp3 + i3, comp1 + i1, sErr)) goto MULTIPLY_ERR;
				bAdd = false;
			}
		}
		/* Else, copy it over */
		if(bAdd){
			_Units_compCopy(comp3 + len3, comp1 + i1);
			++len3;
		}
	}
	
	/* Really should do better than copy and paste here --cwp */
	for(i2 = 0; i2 < len2; ++i2){
		
		/* If component is already in the output, just accumulate powers */
		bAdd = true;
		for(i3 = 0; i3 < len3; ++i3){
			if(strcmp(comp2[i2].sName, comp3[i3].sName) == 0){
				if(! _Units_accumPowers(comp3 + i3, comp2 + i2, sErr)) goto MULTIPLY_ERR;
				bAdd = false;
			}
		}
		/* Else, copy it over */
		if(bAdd){
			_Units_compCopy(comp3 + len3, comp2 + i2);
			++len3;
		}
	}
	
	/* Components that cancelled drop out */
	int nKeep = 0;
	for(i3 = 0; i3 < len3; ++i3){
		if(comp3[i3].nExpNum == 0) continue;
		if(nKeep != i3) _Units_compCopy(comp3 + nKeep, comp3 + i3);
		++nKeep;
	}
	len3 = nKeep;
	if(len3 == 0) return DASUNITS_DIMENSIONLESS;

	/* Sort positive first and use the sort order tags */
	qsort(comp3, len3, sizeof(struct base_unit), _Units_positiveFirst);

	int iUnit = _Units_fromCompAry(comp3, len3, sErr);
	if(iUnit >= 0) return g_lUnits[iUnit];

MULTIPLY_ERR:
	if(sErr[0] != '\0')
		daserrf(DASERR_UNITS, "Can't multiply units '%s' by '%s', %s", ut1, ut2, sErr);
	return NULL;
}

DasUnits DasUnits_pow(DasUnits unit, int power)
{
	if( unit == DASUNITS_DIMENSIONLESS) return unit;
	
	if( Units_isPoint(unit) ){
		daserrf(15, "Units '%s' are an offset from an epoch, these are not"
			           " usable in algebraic operations.  Use Unit_interval() to get "
					     "an invertible unit type first.", unit);
		return NULL;
	}
	
	if(power == 0) return DASUNITS_DIMENSIONLESS;

	struct base_unit comp[_MAX_NUM_COMP] = { {{'\0'}, {'\0'}, 0, 0, 0} };
	char sErr[_UNITS_PARSE_ERR_SZ] = {'\0'};
	int i, len = 0;

	/* Bounding the power keeps the product below within an int */
	if((power < -_UNITS_MAX_POW)||(power > _UNITS_MAX_POW)){
		_units_err(sErr, "the power is beyond +/-%d", _UNITS_MAX_POW);
		goto POWER_ERR;
	}

	if( (len=_Units_strToComponents(unit,comp,_MAX_NUM_COMP, sErr)) < 0)
		goto POWER_ERR;

	for(i = 0; i<len; ++i){
		comp[i].nExpNum *= power;
		_Units_reduceExp(comp + i);
		if(! _Units_powInRange(comp + i, sErr)) goto POWER_ERR;
	}

	/* Sort positive first and use the sort order tags */
	qsort(comp, len, sizeof(struct base_unit), _Units_positiveFirst);

	int iUnit = _Units_fromCompAry(comp, len, sErr);
	if(iUnit >= 0) return g_lUnits[iUnit];

POWER_ERR:
	if(sErr[0] != '\0')
		daserrf(DASERR_UNITS, "Can't raise units '%s' to the power %d, %s",
		          unit, power, sErr);
	return NULL;
}

DasUnits DasUnits_root(DasUnits unit, int root)
{
	if(root < 1){
		daserrf(15, "Value error root = '%d', expected >= 1", root);
		return NULL;
	}
	if( unit == DASUNITS_DIMENSIONLESS) return unit;
	
	if( Units_isPoint(unit) ){
		daserrf(15, "Units '%s' are an offset from an epoch, these are not"
			           " usable in algebraic operations.  Use Unit_interval() to get "
					     "an invertible unit type first.", unit);
		return NULL;
	}
	
	struct base_unit comp[_MAX_NUM_COMP] = { {{'\0'}, {'\0'}, 0, 0, 0} };
	char sErr[_UNITS_PARSE_ERR_SZ] = {'\0'};
	int i, len = 0;

	/* Bounding the root keeps the product below within an int */
	if(root > _UNITS_MAX_POW){
		_units_err(sErr, "the root is beyond %d", _UNITS_MAX_POW);
		goto ROOT_ERR;
	}

	if( (len=_Units_strToComponents(unit,comp,_MAX_NUM_COMP, sErr)) < 0)
		goto ROOT_ERR;

	for(i = 0; i<len; ++i){
		comp[i].nExpDenom *= root;
		_Units_reduceExp(comp + i);
		if(! _Units_powInRange(comp + i, sErr)) goto ROOT_ERR;
	}

	/* Sort positive first and use the sort order tags */
	qsort(comp, len, sizeof(struct base_unit), _Units_positiveFirst);

	int iUnit = _Units_fromCompAry(comp, len, sErr);
	if(iUnit >= 0) return g_lUnits[iUnit];

ROOT_ERR:
	if(sErr[0] != '\0')
		daserrf(DASERR_UNITS, "Can't take root %d of units '%s', %s",
		          root, unit, sErr);
	return NULL;
}

DasUnits DasUnits_div(DasUnits a, DasUnits b)
{
	return DasUnits_mul( a, DasUnits_pow(b, -1));
}


/* End Units Algebra Section */
/* ************************************************************************** */

/* ************************************************************************** */
/* Generating various strings from units */

char* DasUnits_toLbl(DasUnits unit, char* sBuf, size_t uLen)
{
	if(uLen > 0) sBuf[0] = '\0';
	if(unit == NULL)
		return daserr_nullf(DASERR_UNITS, "Can't label NULL units, they were never set");
	if((unit == DASUNITS_US2000) || (unit == DASUNITS_MJ1958) || (unit == DASUNITS_T2000)
	   || (unit == DASUNITS_T1970) || (unit == DASUNITS_NS1970) || (unit == DASUNITS_UTC)
		|| (unit == DASUNITS_TT2000)|| (unit == DASUNITS_ET2000) ){
		return _prn_fit(sBuf, uLen, _prn_catf(sBuf, uLen, 0, "UTC"));
	}
	
	const char* sUnits = DasUnits_toStr(unit);
	int nOld = _STATE_SEP;
	int nCur = _STATE_INVALID;
	const char* pRead = sUnits;
	const char* pAhead = sUnits + 1;
	int n = 0;   /* output length as info_p.h counts it, may pass uLen */
	bool bError = false;
	
	/* Byte by byte loop to generate the label */
	do{
		/* 1. Determine the current parsing state based off the next character
		 *    assume state is unchanged unless proven otherwise */
		nCur = nOld;
		bError = false;
		
		switch(nOld){
		case _STATE_SEP:
			if(! _Units_isSepByte(*pRead, *pAhead)){
				if((*pRead != '_')&&( _Units_isNameByte(*pRead, *pAhead))) 
					nCur = _STATE_NAME;
				else bError = true;
			}
			break;
		
		case _STATE_NAME:
			if(*pRead == '_'){ nCur = _STATE_SUBOP; break; }
			if(! _Units_isNameByte(*pRead, *pAhead)){
				if(_Units_isSepByte(*pRead, *pAhead)){ nCur = _STATE_SEP; }
				else{
					if(_Units_isOpByte(*pRead, *pAhead)) nCur = _STATE_EXOP;
					else bError = true;
				}
			}
			break;
		
		case _STATE_SUBOP:
			if(! (*pRead == '_')){
				if( _Units_isNameByte(*pRead, *pAhead)) nCur = _STATE_SUB;
				else bError = true; 
			}
			break;
		
		case _STATE_SUB:
			if((*pRead == '_' ) || ! _Units_isNameByte(*pRead, *pAhead)){
				if(_Units_isSepByte(*pRead, *pAhead)){  nCur = _STATE_SEP; }
				else{ 
					if(_Units_isOpByte(*pRead, *pAhead)) nCur = _STATE_EXOP;
					else bError = true; 
				}
			}
			break;
			
		case _STATE_EXOP:
			if(! _Units_isOpByte(*pRead, *pAhead)){
				if( _Units_isExpByte(*pRead, *pAhead)) nCur = _STATE_EXP; 
				else bError = true;
			}
			break;
		
		case _STATE_EXP:
			if(! _Units_isExpByte(*pRead, *pAhead)){
				if( _Units_isSepByte(*pRead, *pAhead)) nCur = _STATE_SEP;
				else bError = true;
			}
			break;
			
		default: /* Byte was not consumed */ break;
		}
		
		if(bError){
			daserrf(15, "Error parsing units string '%s' at byte number %td",
					    sUnits, (pRead - sUnits)+1);
			return NULL;
		}
		
		/* 2. Output special characters for transitions:
		 * 
		 * _STATE_NAME -> _STATE_SUBOP:                --> "!b"
		 * _STATE_SUB  -> _STATE_SEP || _STATE_EXOP:   --> "!n"
		 * _STATE_NAME || _STATE_SUB -> _STATE_EXOP:   --> "!a"
		 * _STATE_EXP -> _STATE_SEP:                   --> "!n"
		 *
		 * Running out of room is not a parse error, it just means NULL at
		 * the end, so counting carries on past uLen.
		*/
		if((nOld == _STATE_NAME) && (nCur == _STATE_SUBOP))
			n = _prn_catf(sBuf, uLen, n, "!b");
		if((nOld == _STATE_SUB) && ((nCur == _STATE_EXOP)||(nCur == _STATE_SEP)))
			n = _prn_catf(sBuf, uLen, n, "!n");
		if(((nOld == _STATE_NAME)||(nOld == _STATE_SUB)) && (nCur == _STATE_EXOP))
			n = _prn_catf(sBuf, uLen, n, "!a");
		if((nOld == _STATE_EXP) && (nCur == _STATE_SEP))
			n = _prn_catf(sBuf, uLen, n, "!n");

		/* 3. If we hit the END separator, quit reading */
		if(*pRead == '\0' ) break;
		
		/* 4. States NAME, SUB, EXP, SEP all just cause byte copy */
		if((nCur == _STATE_NAME)||(nCur == _STATE_SUB)||(nCur == _STATE_EXP)||
		   (nCur == _STATE_SEP))
			n = _prn_catf(sBuf, uLen, n, "%c", *pRead);
		
		nOld = nCur;
		++pRead;
		++pAhead;
		
	} while(true);
	
	return _prn_fit(sBuf, uLen, n);
}

/* ************************************************************************** */
/* Unit Reduction */

static double _Units_reduceComp(struct base_unit* pComp)
{
	/* Special Case reductions */
	int nBytes = strlen(pComp->sName);
	if(nBytes == 0) return 1.0;  /* Good ole unitless */
	
	double rFactor = 1.0;
	
	/* First handle complete names that may look like something with metric
	 * prefixes included but really don't have those (ex: days looks like 
	 * 'deca' 'ys', whatever 'ys' units are) */

	int i = 0;
	for(i = 0; i < NUM_ADHOC; ++i){
		if( strcasecmp(pComp->sName, g_sAdHocFrom[i]) == 0){
			strncpy(pComp->sName, g_sAdHocTo[i], _COMP_MAX_NAME);
			
			rFactor *= pow(
				g_rAdHocFactor[i],
				pComp->nExpNum / ((double)(pComp->nExpDenom))
			);
			return rFactor;
		}
	}
	
	/* If the end of the unit looks like a full metric unit name (plus an 
	 * optional ending 's'),  replace it with it's base unit symbol.  This
	 * prevents units with names that start with one of the SI prefixes
	 * from being misinterpreted.  Save the replacement spot so that searches
	 * for prefixes don't run past this point */
	int nSiLen = 0, iOffset = 0, iReplace = -1;
	int nNameLen = strlen(pComp->sName);
	for(i = 0; i < NUM_SI_NAME; ++i){
		nSiLen = strlen(g_sSiName[i]);
		if(nNameLen < nSiLen) continue;
		iOffset = nNameLen - nSiLen;
		iReplace = -1;
		if( strcmp(pComp->sName + iOffset, g_sSiName[i] ) == 0){
			iReplace = iOffset;
		}
		else{
			if( (iOffset > 0) && (pComp->sName[nNameLen - 1] == 's') &&
				 (strncmp(pComp->sName + iOffset - 1, g_sSiName[i], nSiLen) == 0))
				iReplace = iOffset -1;
		}
		
		if(iReplace > -1){
			memset(pComp->sName + iReplace, 0, nNameLen - iOffset);
			strcpy(pComp->sName + iReplace, g_sSiSymbol[i]);
			nBytes = strlen(pComp->sName);
			break;
		}
	}
	
	/* First search for metric prefix names.  This allows for weird stuff like 
	 * nanodays.  If the tail end of the string was replaced then don't compare
	 * past the iReplace index, we know this is not part of the prefix. */
	int nPreBytes = 0;
	double rExp = 1.0;
	char sBuf[_COMP_MAX_NAME] = {'\0'};
	bool bFoundSiPreName = false;
	if(iReplace != 0){   /* no prefix bytes present if iReplace == 0 */
		for(i = 0; i < NUM_SI_PREFIX; ++i){
			nPreBytes = strlen(g_sSiPreName[i]);
			
			/* If we know the size of the prefix and it ain't this length skip it */
			if((iReplace != -1)&&(nPreBytes != iReplace)) continue;
			
			/* Have to have a least 1 char for base unit*/
			if(nPreBytes > (nBytes - 1)) continue;
		
			if(strncmp(pComp->sName, g_sSiPreName[i], nPreBytes) == 0){
			
				/* remove SI prefix */
				strncpy(sBuf, pComp->sName + nPreBytes, _COMP_MAX_NAME - 1);
				memset(pComp->sName, 0, _COMP_MAX_NAME);
				strcpy(pComp->sName, sBuf);
				nBytes = strlen(pComp->sName);
			
				/* Calculate adjustment factor to move old values to these units */
				rExp = g_nSiPrePower[i] * pComp->nExpNum;
				rExp /= (double)(pComp->nExpDenom);
				rFactor = pow(10.0, rExp);
				bFoundSiPreName = true;
				break;
			}
		}
	}
	
	/* Now try to find metric prefix symbols. */
	int j = 0;
	bool bOkayReduceSiPre = false;
	if(! bFoundSiPreName){
		
		/* Test to see if it's okay to reduce metric prefix symbols.  We allow
		 * this if the tail of the string looks like a metric base symbol and the 
		 * rest of the string looks like a metric prefix.
		 * example using the word 'cats'
		 * 
		 *  cats -> tail matches 's', 
		 *  cat -> head matches nothing, don't allow reduction */
		for(i = 0; i < NUM_SI_NAME; ++i){
			
			/* Tail check */
			nSiLen = strlen(g_sSiSymbol[i]);
			nNameLen = strlen(pComp->sName);
			if( (iOffset = nNameLen - nSiLen) <= 0) continue;
			
			if( strcmp(pComp->sName + iOffset, g_sSiSymbol[i] ) == 0){
			
				/* Head check */
				for(j = 0; j < NUM_SI_PREFIX; ++j){					
					if( strncmp(pComp->sName, g_sSiPreSym[j], iOffset) == 0){
						bOkayReduceSiPre = true;
						break;
					}
				}
			}
		}
		
		/* Now try metric prefix symbols (if allowed), if any are found reduce 
		 * to base unit */
		if(bOkayReduceSiPre ){
			for(i = 0; i < NUM_SI_PREFIX; ++i){
				nPreBytes = strlen(g_sSiPreSym[i]);
		
				/* Have to have a least 1 char for base unit*/
				if(nPreBytes > (nBytes - 1)) continue;
		
				if(strncmp(pComp->sName, g_sSiPreSym[i], nPreBytes) == 0){
			
					/* remove SI prefix */
					strncpy(sBuf, pComp->sName + nPreBytes, _COMP_MAX_NAME - 1);
					memset(pComp->sName, 0, _COMP_MAX_NAME);
					strcpy(pComp->sName, sBuf);
			
					/* Calculate adjustment factor to move old values to these units */
					rExp = g_nSiPrePower[i] * pComp->nExpNum;
					rExp /= (double)(pComp->nExpDenom);
					rFactor = pow(10.0, rExp);
					bFoundSiPreName = true;
					break;
				}
			}
		}
	}
	
	/* If I found an SI prefix name, it could have been applied to one of our 
	 * adhoc types, double check reduction for those before leaving */
	for(i = 0; i < NUM_ADHOC; ++i){
		if( strcasecmp(pComp->sName, g_sAdHocFrom[i]) == 0){
			strncpy(pComp->sName, g_sAdHocTo[i], _COMP_MAX_NAME);

			rFactor *= pow(
				g_rAdHocFactor[i],
				pComp->nExpNum / ((double)(pComp->nExpDenom))
			);
			return rFactor;
		}
	}	
	
	/* Lastly, do SINGLE Component SI decomposition.  If you want multi item
	 * decomposition, integrate UDUNITS2 into das2 */
	if(strcasecmp(pComp->sName, "Hz") == 0){
		pComp->nExpNum *= -1;
		pComp->sName[0] = 's'; pComp->sName[1] = '\0';
	}
	
	return rFactor;
}

/* Returns the scale factor to the reduced units.  Merging same-named
 * components can push an exponent out of range, then *pLen is set to -1
 * and sErr says why. */
static double _Units_reduce(struct base_unit* pComp, int* pLen, char* sErr)
{
	int i = 0;
	double rFactor = 1.0;
	
	/* Gather up the cumulative reduction factor */
	for(i = 0; i < *pLen; ++i) 
		rFactor *= _Units_reduceComp(pComp + i);
	
	/* Now put resulting components in canonical form */
	
	/* Sort items placing adjacent unit names together */
	qsort(pComp, *pLen, sizeof(struct base_unit), _Units_adjacentNames);
	
	/* Combine adjacent, careful adjacent powers can cancel out! */
	i = 1;
	int j = 0;
	while(i < *pLen){
		/* Probably can't use no-case compare here, SI units are case specific */
		if(strcmp(pComp[i-1].sName, pComp[i].sName) == 0){
			
			/* Merge down exponents */
			if(! _Units_accumPowers(pComp + i - 1, pComp + i, sErr)){
				*pLen = -1;
				return rFactor;
			}

			/* Shift down components by at least 1, 2 if they cancel */
			if(pComp[i-1].nExpNum == 0){
				for(j = i-1; j < (*pLen - 2); ++j)
					_Units_compCopy(pComp + j, pComp + j + 2);
			
				*pLen = *pLen - 2;                         /* Reduce array length */				
			}
			else{
				for(j = i; j < (*pLen - 1); ++j)
					_Units_compCopy(pComp + j, pComp + j + 1);
			
				*pLen = *pLen - 1;                         /* Reduce array length */
			}
		}
		else{
			++i;
		}
	}
	
	/* Now sort using our positive first scheme */
	qsort(pComp, *pLen, sizeof(struct base_unit), _Units_positiveFirst);
	
	return rFactor;
}

DasUnits DasUnits_reduce(DasUnits orig, double* pFactor){
	*pFactor = 1.0;  /* The header's promise, the early return below needs it */
	struct base_unit aComp[_MAX_NUM_COMP];
	memset(aComp, 0, sizeof(struct base_unit)*_MAX_NUM_COMP);
	
	char sErr[_UNITS_PARSE_ERR_SZ] = {'\0'};

	int nComp = _Units_strToComponents(orig, aComp, _MAX_NUM_COMP, sErr);
	if(nComp < 0){
		if(sErr[0] != '\0')
			daserrf(DASERR_UNITS, "Can't reduce units '%s', %s", orig, sErr);
		return orig;
	}

	*pFactor = _Units_reduce(aComp, &nComp, sErr);

	int iUnit = (nComp < 0) ? -1 : _Units_fromCompAry(aComp, nComp, sErr);
	if(iUnit >= 0) return g_lUnits[iUnit];

	if(sErr[0] != '\0')
		daserrf(DASERR_UNITS, "Can't reduce units '%s', %s", orig, sErr);
	return NULL;
}

/* ************************************************************************** */
/* Construct Unit singletons using strings  */

DasUnits DasUnits_fromStr(const char* string) 
{
	/* NULL is a caller bug.  Everything else is input, and bad input is a
	   warning plus a NULL return; the caller decides what that costs. */
	if(string == NULL)
		return daserr_nullf(DASERR_UNITS, "NULL units string, use \"\" for dimensionless");

	/* Advance to the first non space and non-null character in the string */
	while( isspace((unsigned char)*string) && *string != '\0') string++;
	if(*string == '\0') return DASUNITS_DIMENSIONLESS;

	/* Check the length before copying, a units string that won't fit is
	   rejected, never truncated into something it isn't */
	size_t uLen = strlen(string);
	if(uLen >= _UNITS_STR_SZ){
		daslog_warnf("Can't parse units '%.40s...', longer than %d bytes",
		              string, _UNITS_STR_SZ - 1);
		return NULL;
	}
	char sBuf[_UNITS_STR_SZ] = {'\0'};
	memcpy(sBuf, string, uLen);

	/* Initialize our list if this is the first time */
	if(g_lUnits[0] == NULL){
		daserrf(DASERR_INIT, "Call daslib_init() before using Units functions");
		return NULL;
	}
	
	/* Hack in time unit collapse for now, make unit synonyms general later */
	if(strcasecmp(sBuf, "sec") == 0) return DASUNITS_SECONDS;
	if(strncasecmp(sBuf, "second", 6) == 0) return DASUNITS_SECONDS;
	if(strcasecmp(sBuf, "millisec") == 0) return DASUNITS_MILLISECONDS;
	if(strcasecmp(sBuf, "microsec") == 0) return DASUNITS_MICROSECONDS;
	if(strcasecmp(sBuf, "nanosec") == 0) return DASUNITS_NANOSECONDS;
	if(strcasecmp(sBuf, "hertz") == 0) return DASUNITS_HERTZ;
	
	/* Decompose any old Latin-1 Supplemental microsign characters into lower case
	   greek mu.  */
	char* pFind = NULL;
	const char* sRep = "μ";
	if( (pFind = strstr(sBuf, "µ")) != NULL){ 
		pFind[0] = sRep[0]; pFind[1] = sRep[1]; 
	}
	
	/* Decompose any ohm sign characters into Greek capital omegas, since the
	 * ohm sign takes 3 bytes, but the capital omega takes 2 we have to shift
	 * down the bytes */
	sRep = "Ω";
	char* pChar = NULL;
	if( (pFind = strstr(sBuf, "Ω")) != NULL){
		pFind[0] = sRep[0]; pFind[1] = sRep[1];
		for(pChar = pFind +2; *pChar != '\0'; ++pChar) *pChar = *(pChar+1);
	}
	
	/* Since that's all the special characters we care about, don't worry about 
	 * general unicode decomposition */
	
	/* See if this exact unit string was hit before */
	int i = 0;
	for(i = 0; g_lUnits[i] != NULL && i < NUM_UNITS; i++)
		if(strcmp(sBuf, g_lUnits[i]) == 0) return g_lUnits[i];
		
	/* Well, can't avoid general unit parsing now.  See if the reduced form of
	 * any units are equivalent to the reduced form of these units */
	
	struct base_unit lComp[_MAX_NUM_COMP];
	char sErr[_UNITS_PARSE_ERR_SZ] = {'\0'};
	int nComp = _Units_strToComponents(sBuf, lComp, _MAX_NUM_COMP, sErr);
	if(nComp < 0){
		if(sErr[0] != '\0')
			daslog_warnf("Can't parse units '%s', %s", string, sErr);
		return NULL;
	}

	struct base_unit lReduced[_MAX_NUM_COMP];
	int nReduced = _Units_copy(lReduced, lComp, nComp);

	double rReduceFactor = _Units_reduce(lReduced, &nReduced, sErr);
	if(nReduced < 0){
		daslog_warnf("Can't parse units '%s', %s", string, sErr);
		return NULL;
	}

	struct base_unit lOther[_MAX_NUM_COMP];
	int nOther = 0;
	double rOtherFactor = 0;
	for(i = 0; g_lUnits[i] != NULL && i < NUM_UNITS; ++i){
		
		if(Units_isPoint(g_lUnits[i])) continue;

		/* Everything registered was parsed or built here first, so a failure
		   is a bug, not bad input */
		nOther = _Units_strToComponents(g_lUnits[i], lOther, _MAX_NUM_COMP, sErr);
		if(nOther < 0){
			daserrf(DASERR_UNITS, "Registered units '%s' don't parse, %s",
			          g_lUnits[i], sErr);
			return NULL;
		}

		if(nOther != nReduced) continue;
		
		rOtherFactor = _Units_reduce(lOther, &nOther, sErr);
		if(nOther < 0){
			daserrf(DASERR_UNITS, "Registered units '%s' don't reduce, %s",
			          g_lUnits[i], sErr);
			return NULL;
		}
		if(rOtherFactor != rReduceFactor) continue;
		
		if( _Units_reducedEqual(lReduced, lOther, nOther))
			return g_lUnits[i];
	}
	
	/* Nope, these are completely new, make new using string that preserves the
	 * original order.  Ideally we would collapse units all the units we could
	 * while preserving a scaling factor of 1.0 at this point. */
	int iUnit = _Units_fromCompAry(lComp, nComp, sErr);
	if(iUnit >= 0) return g_lUnits[iUnit];

	if(sErr[0] != '\0')
		daslog_warnf("Can't register units '%s', %s", string, sErr);
	return NULL;
}


/* ************************************************************************* */
/* Numeric Value Conversion */

/* General Rules:  Time point units convert, special built in conversions
 * work, and anything that is a pile of SI units can convert */
bool DasUnits_canConvert(DasUnits from, DasUnits to )
{  
	if(to == NULL && from == NULL) return true; /* <-- Not sure about this */
	if(to == NULL || from == NULL) return false; /* <-- Sure about this */

	if(strcmp(from, to) == 0) return true;
	if(DasUnits_isTimePoint(from) && DasUnits_isTimePoint(to)) return true;
	
	struct base_unit aCompFrom[_MAX_NUM_COMP];
	memset(aCompFrom, 0, sizeof(struct base_unit)*_MAX_NUM_COMP);
	int nCompFrom = 0;
	struct base_unit aCompTo[_MAX_NUM_COMP];
	memset(aCompTo, 0, sizeof(struct base_unit)*_MAX_NUM_COMP);
	int nCompTo = 0;

	/* A predicate: units that don't parse can't convert, and saying so is
	   the whole answer, so the reason is dropped */
	char sErr[_UNITS_PARSE_ERR_SZ] = {'\0'};
	nCompFrom = _Units_strToComponents(from, aCompFrom, _MAX_NUM_COMP, sErr);
	if( nCompFrom < 0) return false;

	nCompTo = _Units_strToComponents(to, aCompTo, _MAX_NUM_COMP, sErr);
	if(nCompTo < 0) return false;
		
	_Units_reduce(aCompFrom, &nCompFrom, sErr);
	_Units_reduce(aCompTo, &nCompTo, sErr);

	if((nCompFrom < 0)||(nCompTo < 0)) return false;
	if(nCompFrom != nCompTo) return false;
	
	/* Since these are in a canonical order, if two components have different
	 * base units at any point, or different exponents at any point then they 
	 * don't convert */
	for(int i = 0; i < nCompFrom; i++){
		if(strcasecmp(aCompFrom[i].sName, aCompTo[i].sName) != 0) return false;
		if(aCompFrom[i].nExpNum != aCompTo[i].nExpNum) return false;
		if(aCompFrom[i].nExpDenom != aCompTo[i].nExpDenom) return false;
	}
	
	return true;
}

/* Degrees and radians do not convert to each other here, so each is asked
   about in turn.  The SI name table compares case, so "Radians" does not
   reduce to "rad" and the bare word is looked for by name as well.  It
   must be the whole string: "Radians s**-1" is not an angle. */
bool DasUnits_isAngle(DasUnits units)
{
	if(units == NULL) return false;
	if(DasUnits_canConvert(units, DASUNITS_DEGREES)) return true;
	if(DasUnits_canConvert(units, "rad")) return true;

	if(strncasecmp(units, "radian", 6) != 0) return false;
	return (units[6] == '\0') || ((strncasecmp(units + 6, "s", 1) == 0) && (units[7] == '\0'));
}

/* Thanks SPICE leapseconds.tls kernel! -cwp */
#define K   1.657e-3
#define EB  1.671e-2
#define M0  6.239996
#define M1  1.99096871e-7

/** Convert SPICE ephemeris time to TT2000
 *
 * Uses the TDB-TT periodic terms from the SPICE leapseconds kernel, no SPICE
 * library call.  Good to the kernel's own approximation, not to 16 digits.
 *
 * @param rET seconds past J2000 in TDB (SPICE ET, DASUNITS_ET2000)
 * @returns nanoseconds past J2000 in TT (DASUNITS_TT2000), as a double
 */
static double Units_et2k_to_tt2k(double rET)
{
	double M = M0 + M1*rET;
	double E = M + EB * sin(M);
	double rTT = rET - K * sin( E );
	return rTT*1e9;
}

/* TODO:
 *   Calculations below depend on sin(TT*1e-9) and sin(ET) being almost
 *   identical, which they are, however this conversion could be made to
 *   exactly match SPICE to 16 decimal places.  To do so, change the TT
 *   to ET constants ever so slightly.
 */

/** Convert TT2000 to SPICE ephemeris time, the inverse of Units_et2k_to_tt2k()
 *
 * @param rTT nanoseconds past J2000 in TT (DASUNITS_TT2000)
 * @returns seconds past J2000 in TDB (SPICE ET, DASUNITS_ET2000)
 */
static double Units_tt2k_to_et2k(double rTT)
{
	double M = M0 + M1*(rTT*1e-9);  /* rTT ~ rET Assumption not full proof near J000 epoch */
	double E = M + EB * sin(M);
	double rET = rTT*1e-9 + K * sin( E );
	return rET;
}

#undef K
#undef EB
#undef M0
#undef M1


/* Special conversion helpers, needs an upgrade when we switch to datums */
static double _Units_convertToUS2000( double value, DasUnits fromUnits ) 
{
	/* Singleton nature of units pointers allows for faster pointer compares
	 * instead of strcmp calls */
	if(fromUnits == DASUNITS_US2000) return value;
	if(fromUnits == DASUNITS_T2000)  return value * 1.0e6;
	if(fromUnits == DASUNITS_MJ1958) return (value - 15340) * 86400 * 1e6;
	if(fromUnits == DASUNITS_T1970)  return (value - 946684800 ) * 1e6;
	if(fromUnits == DASUNITS_NS1970) return (value - 9.466848e+17 ) * 1e-3;
	if(fromUnits == DASUNITS_TT2000) return das_tt2K_to_us2K(value);
	if(fromUnits == DASUNITS_ET2000){
		value = Units_et2k_to_tt2k(value);
		return das_tt2K_to_us2K(value);
	} 
	daserrf(DASERR_UNITS,
		"unsupported conversion to US2000 from %s\n", DasUnits_toStr(fromUnits)
	);
	return DASVAL_FILL;
}

static double _Units_convertFromUS2000( double value, DasUnits toUnits ) {
	
	/* Singleton nature of units pointers allows for faster case usage
	 * instead of strcmp calls */
	if(toUnits == DASUNITS_US2000) return value;
	if(toUnits == DASUNITS_T2000)  return value * 1e-6;
	if(toUnits == DASUNITS_MJ1958) return value / ( 86400 * 1e6 ) + 15340;
	if(toUnits == DASUNITS_T1970)  return value / 1e6 + 946684800;
	if(toUnits == DASUNITS_NS1970) return (value + 9.466848e+14) * 1e3;
	if(toUnits == DASUNITS_TT2000) return das_us2K_to_tt2K(value);
	if(toUnits == DASUNITS_ET2000){
		value = das_us2K_to_tt2K(value);
		return Units_tt2k_to_et2k(value);
	}
	
	daserrf(DASERR_UNITS,
		"unsupported conversion from US2000 to %s\n", DasUnits_toStr(toUnits)
	);
	return DASVAL_FILL;
}


double DasUnits_convert(double rFrom, DasUnits from, DasUnits to)
{
	/* Up top since the error exit below reads it from every path */
	char sErr[_UNITS_PARSE_ERR_SZ] = {'\0'};

	/* Check for same units */
	if((to == NULL) && (from == NULL)) 
		return rFrom;
	if((to != NULL) && (from != NULL) && (strcmp(to, from) == 0))
		return rFrom;

	/* Not the same an NULL doesn't compare with anything */
	if((to == NULL)||(from == NULL))
		goto Units_convertTo_Error;
	
	double rUs2k = 0.0, rTo = 0.0;
	if(DasUnits_isTimePoint(to) && DasUnits_isTimePoint(from)){
		/* TT2000 & ET2000 have no time loss across leap seconds, don't 
		   go out to a lossy time when converting between the two */
		if((to == DASUNITS_ET2000)&&(from == DASUNITS_TT2000))
			return Units_tt2k_to_et2k(rFrom);
		if((to == DASUNITS_TT2000)&&(from == DASUNITS_ET2000))
			return Units_et2k_to_tt2k(rFrom);
		
		rUs2k = _Units_convertToUS2000( rFrom, from );
		rTo = _Units_convertFromUS2000( rUs2k, to );
		
		return rTo; /* D2 */
	}
	
	struct base_unit aCompForm[_MAX_NUM_COMP];
	int nCompFrom = 0;
	memset(aCompForm, 0, sizeof(struct base_unit)*_MAX_NUM_COMP);
	struct base_unit aCompTo[_MAX_NUM_COMP];
	int nCompTo = 0;
	memset(aCompTo, 0, sizeof(struct base_unit)*_MAX_NUM_COMP);
	
	if( (nCompFrom = _Units_strToComponents(from, aCompForm, _MAX_NUM_COMP, sErr))  < 0)
		goto Units_convertTo_Error;
	if( (nCompTo = _Units_strToComponents(to, aCompTo, _MAX_NUM_COMP, sErr))  < 0)
		goto Units_convertTo_Error;
	
	double rFactorForm, rFactorTo;
	
	rFactorForm = _Units_reduce(aCompForm, &nCompFrom, sErr);
	rFactorTo = _Units_reduce(aCompTo, &nCompTo, sErr);

	if((nCompFrom < 0)||(nCompTo < 0)) goto Units_convertTo_Error;
	if(nCompFrom != nCompTo) goto Units_convertTo_Error;
	
	/* Since these are in a canonical order, if two components have different
	   base units at any point, then they don't convert */
	for(int i = 0; i < nCompFrom; i++)
		if(strcasecmp(aCompForm[i].sName, aCompTo[i].sName) != 0) 
			goto Units_convertTo_Error;
	
	rTo = rFrom * (rFactorForm / rFactorTo);
	
	return rTo; /* ... D2 */
	
Units_convertTo_Error:
	if(sErr[0] != '\0')
		daserrf(DASERR_UNITS, "Unit types %s and %s are not convertible, %s",
		          to, from, sErr);
	else
		daserrf(15, "Unit types %s and %s are not convertible.", to, from);
	return DASVAL_FILL;
}


/* ************************************************************************* */
/* Epoch Times to Calendar Times */

/* Unix to calendar time helper from musl libc.  Thanks Rich Felker!  
   (https://git.musl-libc.org/cgit/musl/tree/COPYRIGHT?h=v0.9.15)

   Converted by cwp to use fixed types so that <limits.h> is not needed.
*/
/* 2000-03-01 (mod 400 year, immediately after feb29 */
#define LEAPOCH (946684800LL + 86400*(31+29))

#define DAYS_PER_400Y (365*400 + 97)
#define DAYS_PER_100Y (365*100 + 24)
#define DAYS_PER_4Y   (365*4   + 1)

#define DAS_INT32_MIN -2147483648LL
#define DAS_INT32_MAX 2147483647LL

static das_errcode unixToCalDate(DasTime* pDt, int64_t nUnix)
{
	int64_t days, secs;
	int32_t remdays, remsecs, remyears;
	int32_t qc_cycles, c_cycles, q_cycles;
	int32_t years, months;
	int32_t yday, leap;
	static const char days_in_month[] = {31,30,31,30,31,31,30,31,30,31,31,29};

	/* Reject time_t values whose year would overflow int32 */
	if ((nUnix < (DAS_INT32_MIN * 31622400LL)) || (nUnix > (DAS_INT32_MAX * 31622400LL))){
		return daserrf(DASERR_UNITS, "Unix time value %" PRId64 " would overflow during conversion", nUnix);
	}

	secs = nUnix - LEAPOCH;
	days = secs / 86400;
	remsecs = secs % 86400;
	if (remsecs < 0) {
		remsecs += 86400;
		days--;
	}

	qc_cycles = days / DAYS_PER_400Y;
	remdays = days % DAYS_PER_400Y;
	if (remdays < 0) {
		remdays += DAYS_PER_400Y;
		qc_cycles--;
	}

	c_cycles = remdays / DAYS_PER_100Y;
	if (c_cycles == 4) c_cycles--;
	remdays -= c_cycles * DAYS_PER_100Y;

	q_cycles = remdays / DAYS_PER_4Y;
	if (q_cycles == 25) q_cycles--;
	remdays -= q_cycles * DAYS_PER_4Y;

	remyears = remdays / 365;
	if (remyears == 4) remyears--;
	remdays -= remyears * 365;

	leap = !remyears && (q_cycles || !c_cycles);
	yday = remdays + 31 + 28 + leap;
	if (yday >= 365+leap) yday -= 365+leap;

	years = remyears + 4*q_cycles + 100*c_cycles + 400*qc_cycles;

	for (months=0; days_in_month[months] <= remdays; months++)
		remdays -= days_in_month[months];

	if (years+100 > DAS_INT32_MAX || years+100 < DAS_INT32_MIN)
		return -1;

	pDt->year  = years + 2000;
	pDt->month = months + 3;
	if( pDt->month > 12 ){
		pDt->month -= 12;
		pDt->year++;
	}
	pDt->mday   = remdays + 1;
	pDt->yday   = yday + 1;
	pDt->hour   = remsecs / 3600;
	pDt->minute = remsecs / 60 % 60;
	pDt->second = (double) (remsecs % 60);

	return DAS_OKAY;
}

/* Note, no time parsing is included in this module, that is the job of the
   parsetime.c file and it's public interface */

double DasTime_pointToSod(double rVal, DasUnits epoch_units ) 
{
	/* For calendar units that start from integer days, convert to fractional days */
	if(epoch_units == DASUNITS_US2000)
		rVal /= (24.0 * 60 * 60 * 1000 * 1000);
	else if((epoch_units == DASUNITS_T1970)||(epoch_units == DASUNITS_T2000))
		rVal /= (24.0 * 60 * 60);
	else if (epoch_units == DASUNITS_NS1970) 
		rVal /= (24.0 * 60 * 60 * 1000 * 1000 * 1000);
	else if (epoch_units != DASUNITS_MJ1958)
		goto GENERIC;  

	/* Get the fraction towards zero, but return fraction from start of day */
	double rFrac = rVal - ((int64_t)rVal);
	if(rVal >= 0)
		return 86400.0 * rFrac;
	else
		return 86400.0 - (86400.0)*rFrac;

	/* Handle other time types with via default calc */
	double xx;
GENERIC:
	xx = DasUnits_convert( rVal, epoch_units, DASUNITS_T2000 );
	double result;
	if(xx<0){
		xx= fmod( xx, 86400 );
		if(xx == 0)
			result= 0;
		else
			result= 86400+xx;
	} 
	else{
		result= fmod( xx, 86400 );
	}
	return result;
}

/* TODO: Bugged! Julian days start an NOON not midnight! */
int DasTime_pointToJdn( double time, DasUnits units)
{
	double rDays = DasUnits_convert(time, units, DASUNITS_MJ1958);

	return (int)floor(rDays) + DAS_MJ1958_EPOCH;
}


static int days[2][14] = {
  { 0, 0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334, 365 },
  { 0, 0, 31, 60, 91, 121, 152, 182, 213, 244, 274, 305, 335, 366 } };

#define LEAP(y) ((y) % 4 ? 0 : ((y) % 100 ? 1 : ((y) % 400 ? 0 : 1)))

das_errcode DasTime_fromPoint(DasTime* pDt, double value, DasUnits epoch_units)
{
	DasTime_clear(pDt);

#define SEC_1970_TO_2000 (30*365*86400 + 7*86400) /* 30 years and 7 leap days */
#define DAY_1958_TO_1970 (12*365 + 3)             /* 12 years and 3 leap days */
	double rUnix;
	
	/* If this is SPICE ephemeris time we'll need to convert to TT2k first */
	if(epoch_units == DASUNITS_ET2000){
		value = Units_et2k_to_tt2k(value);
		epoch_units = DASUNITS_TT2000;
	}

	/* If input is TT2K, use a dedicated converter that allows seconds field > 59 */
	if(epoch_units == DASUNITS_TT2000){

		long long ntt2k = (long long) value;
		
		double yr, mo, dy, hr, mi, sc, ms, us, ns;
		das_tt2K_to_utc(ntt2k, &yr, &mo, &dy, &hr, &mi, &sc, &ms, &us, &ns);
		
		pDt->year = yr; pDt->month = mo; pDt->mday = dy; pDt->hour = hr;
		pDt->minute = mi; 
		
		pDt->second = sc + ms*1e-3 + us*1e-6 + ns*1e-9;
	
		/* Set yday manually, can't use dt_norm due to leap seconds */
		pDt->yday = days[ LEAP(pDt->year) ][pDt->month] + pDt->mday;
		
		return DAS_OKAY;
	}
	/* Convert to Unix time, then calculate values from there */
	else if(epoch_units == DASUNITS_T1970)  rUnix = value;
	else if(epoch_units == DASUNITS_NS1970) rUnix = value * 1e-9;
	else if(epoch_units == DASUNITS_T2000)  rUnix = value + 946684800.0;
	else if(epoch_units == DASUNITS_US2000) rUnix = (value * 1e-6) + 946684800.0;
	else if(epoch_units == DASUNITS_MJ1958) rUnix = (value - DAY_1958_TO_1970)*86400.0;
	else{
		return daserrf(DASERR_UNITS, 
			"Date-time conversion of %s values not supported", DasUnits_toStr(epoch_units)
		);
	}

	/* For negative fractional seconds actually get the date for the previous
	   second and the opposite part of the fractional second */
	int64_t nUnix = (int64_t)rUnix;
	double rRem = rUnix - (double)nUnix;

	das_errcode nRet;
	if(rRem >= 0){
		nRet = unixToCalDate(pDt, nUnix);
		pDt->second += rRem;
	}
	else{
		nRet = unixToCalDate(pDt, nUnix - 1);
		pDt->second += (1.0 + rRem);
	}	
	return nRet;

	//int julian = DasTime_pointToJdn(value, epoch_units);

	/* Break the Julian day apart into month, day year.  This is based on
    * http://en.wikipedia.org/wiki/Julian_day
	 */
	/* int j = julian + 32044;
	int g = j / 146097;
	int dg = j % 146097;
	int c = (dg / 36524 + 1) * 3 / 4;
	int dc = dg - c * 36524;
	int b = dc / 1461;
	int db = dc % 1461;
	int a = (db / 365 + 1) * 3 / 4;
	int da = db - a * 365;
	int y = g * 400 + c * 100 + b * 4 + a;
	int m = (da * 5 + 308) / 153 - 2;
	int d = da - (m + 4) * 153 / 5 + 122;
	int Y = y - 4800 + (m + 2) / 12;
	int M = (m + 2) % 12 + 1;
	int D = d + 1;
	
	double seconds = DasTime_pointToSod(value, epoch_units);
	
	int hour = (int)(seconds/3600.0);
	int minute = (int)((seconds - hour*3600.0)/60.0);
	double justSeconds = seconds - hour*(double)3600.0 - minute*(double)60.0;

	
   pDt->year   = Y;
   pDt->month  = M;
	pDt->mday   = D;
	pDt->hour   = hour;
	pDt->minute = minute;
	pDt->second = justSeconds;
	
	DasTime_normalize(pDt);

	return DAS_OKAY;
	*/
}

double DasTime_toPoint(const DasTime* pDt, DasUnits epoch_units)
{
	/* If input is TT2K, use a dedicated converter that allows seconds field > 59 */
	if((epoch_units == DASUNITS_TT2000)||(epoch_units == DASUNITS_ET2000)){
		/* Same rounding as DasTime_toTt2k(), see the note there */
		double sc = (int)pDt->second; 
		int64_t nNano = llround((pDt->second - sc) * 1.0e9);
		if(nNano > 999999999) nNano = 999999999;
		double ms = (double)(nNano / 1000000);
		double us = (double)((nNano / 1000) % 1000);
		double ns = (double)(nNano % 1000);
		
		/* CDF var-args function *requires* doubles and *can't* tell if it 
		   doesn't get them! */
		double yr = pDt->year;  double mt = pDt->month;  double dy = pDt->mday;
		double hr = pDt->hour;  double mn = pDt->minute;
		
		long long ntt2k = das_utc_to_tt2K(yr, mt, dy, hr, mn, sc, ms, us, ns);

		double rTT2k = (double)ntt2k;

		/* Out convert from TT2K if ET2000 is the actual desire */
		if(epoch_units == DASUNITS_ET2000)
			return Units_tt2k_to_et2k(rTT2k);
		else
			return rTT2k;
	}
	
	double mj1958 = 0.0;
	
	int jd = 367 * pDt->year - 7 * (pDt->year + (pDt->month + 9) / 12) / 4 -
	         3 * ((pDt->year + (pDt->month - 9) / 7) / 100 + 1) / 4 +
	         275 * pDt->month / 9 + pDt->mday + 1721029;

	double ssm = pDt->second + pDt->hour*3600.0 + pDt->minute*60.0;
	
	if( strcmp(epoch_units, DASUNITS_MJ1958) == 0 ) {
		mj1958 = ( jd - (double)DAS_MJ1958_EPOCH ) + ssm / 86400.;
		return mj1958;
	} 
	
	double us2000= ( jd - 2451545 ) * 86400000000. + ssm * 1000000;
	
	if( strcmp(epoch_units, DASUNITS_US2000) == 0 ) return us2000;
	 
	return _Units_convertFromUS2000(us2000, epoch_units);
}

bool DasUnits_canMerge(DasUnits left, int op, DasUnits right){
	if(dasop_isUnary(op)){
		daserrf(DASERR_UNITS, "Expected a binary operation,  '%s' is unary", 
				    dasop_name(op, NULL));
		return false;
	}
	
	bool bCalRight = DasUnits_isTimePoint(right);
	bool bCalLeft  = DasUnits_isTimePoint(left);
	
	if(!bCalRight && !bCalLeft){             /* Normal non epoch stuff */
		if((op == DASOP_MUL)||(op == DASOP_DIV)) return true;
		if((op == DASOP_POW) && (left == DASUNITS_DIMENSIONLESS)) return true;
		
		if((op != DASOP_ADD) && (op != DASOP_SUB)){
			/* Don't recognize these units */
			daserrf(DASERR_UNITS, "Unrecognized binary operation: '%s'", 
					  dasop_name(op, NULL));
			return false;
		}
		
		return DasUnits_canConvert(left, right);
	}
		
	if(bCalRight && bCalLeft)               /* Both are epochs, subtract only */
		return (op == DASOP_SUB);
		
	if(bCalLeft && !bCalRight){             /* differencing to epoch */
		DasUnits interval = DasUnits_toInterval(left);
		return DasUnits_canConvert(interval, right);
	}
	
	/* All that's left is normal on left and epoch on right, can't do this */
	return false;
}
