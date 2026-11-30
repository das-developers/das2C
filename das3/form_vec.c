/* Copyright (C) 2026 Chris Piker <chris-piker@uiowa.edu>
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
 */

/* The free-vector formalism.  See form_vec.h for the parameter set.
 *
 * The reference resolution in _DasFormVec_setParam arrived from
 * datset_3.c's _serial_onOps, where it was sixty lines of one formalism's
 * knowledge sitting in the generic parser.
 *
 * Vector knows about LINEAR, because a vector scaled by a plain number is a
 * vector.  Linear does not know about vector.  form_pos.c knows about
 * THIS file, and never the reverse: a difference of two positions is one of
 * these, so form_pos.c must be able to name a vector as its result.
 */

#define _POSIX_C_SOURCE 200112L

#include <string.h>
#ifndef _WIN32
#include <strings.h>
#else
#define strcasecmp  _stricmp
#define strncasecmp _strnicmp
#endif
#include <stdio.h>
#include <stdlib.h>
#include <math.h>

#include "util.h"
#include "log.h"
#include "value.h"
#include "units.h"
#include "oper.h"

#include "buffer.h"
#include "desc.h"
#include "form.h"
#include "form_lin.h"
#include "form_vec.h"
#include "info_p.h"
#include "form_p.h"

#define REFUSE(...) (daserrf(DASERR_FORM, __VA_ARGS__), dbsRefuse)

#define VEC_DEG2RAD 0.017453292519943295
#define VEC_RAD2DEG 57.29577951308232

/* ************************************************************************* */
/* Coordinate systems                                                        */

/* EVERY SYSTEM'S CANONICAL ORDER IS RIGHT HANDED.  That is the rule the
   orders were chosen to satisfy, not an accident of which library was called
   first, and it is why they are not uniform:

     cartesian           x,      y,      z      x^ cross y^ = z^
     cylindrical         rho,    phi,    z      rho^ cross phi^ = z^
     spherical           r,      theta,  phi    r^ cross theta^ = phi^
     centric             r,      lambda, phi    Up cross East = North
     (position detic)    lambda, phi,    h      East cross North = Up
     (position graphic)  phi,    lambda, h      North cross West = Up

   Spherical uses COLATITUDE from +z; centric uses LATITUDE from the equator.
   Because latitude^ = -colatitude^, the angle slots must SWAP between those
   two to stay right handed -- which is exactly what the table does, and is
   the single easiest thing to get wrong in this file.

   Graphic is the one order that differs from its neighbour, and the reason is
   the same rule: its longitude runs WEST, and West cross North points DOWN, so
   latitude has to take the first slot to keep the triad right handed.  Do not
   "regularize" detic and graphic into one order; what comes out is a
   mirror-image position that looks perfectly reasonable on a plot.

   Graphic is west-positive here by definition, not by derivation.  cspice
   decides the sense from the sign of the body's prime-meridian rate and lets a
   kernel override it per body (BODY<id>_PGR_POSITIVE_LON), so an east-positive
   planetographic system is numerically identical to detic -- same reference
   ellipsoid, same latitude definition -- and is spelled "detic".  Carrying a
   second token for it would be two names for one geometry.

   A vector pointing along increasing values of component i, crossed with one
   along increasing i+1, therefore always points along increasing i+2.  Client
   code and plotting tools rely on that; do not "regularize" these orders.

   cspice draws the same distinctions (recsph_c vs reclat_c, which disagree
   about both the angle and which slot holds the longitude), and
   test/TestSpice.c checks dasvecsys_toCart() and dasvecsys_fromCart() against
   it.  This table is the authority for which slot means what. */

/* Canonical direction symbols, indexed by system code then direction.  A code
   past the geometric six (complex's, say) returns NULL rather than guessing. */
static const char* g_aSysSym[DASVECSYS_MAX + 1][3] = {
	{  "",   "",   ""},   /* DASVECSYS_UNKNOWN */
	{ "x",  "y",  "z"},   /* DASVECSYS_CART    */
	{ "ρ",  "φ",  "z"},   /* DASVECSYS_CYL     */
	{ "r",  "θ",  "φ"},   /* DASVECSYS_SPH     */
	{ "r",  "λ",  "φ"},   /* DASVECSYS_CENTRIC */
	{ "λ",  "φ",  "h"},   /* DASVECSYS_DETIC   */
	{ "φ",  "λ",  "h"}    /* DASVECSYS_GRAPHIC */
};

/* Reluctantly we have Spelled-out twins of the symbol tables for CDF
   readers and other external transport formats.
   same row order: DASVECSYS_UNKNOWN through DASVECSYS_GRAPHIC.  */
static const char* g_aSysName[DASVECSYS_MAX + 1][3] = {
	{ "",       "",       ""     },   /* DASVECSYS_UNKNOWN */
	{ "x",      "y",      "z"    },   /* DASVECSYS_CART    */
	{ "rho",    "phi",    "z"    },   /* DASVECSYS_CYL     */
	{ "r",      "theta",  "phi"  },   /* DASVECSYS_SPH     */
	{ "r",      "lambda", "phi"  },   /* DASVECSYS_CENTRIC */
	{ "lambda", "phi",    "h"    },   /* DASVECSYS_DETIC   */
	{ "phi",    "lambda", "h"    }    /* DASVECSYS_GRAPHIC */
};

const char* dasvecsys_name(uint8_t uSys)
{
	switch(uSys & DASVECSYS_TYPE_MASK){
	case DASVECSYS_CART:    return "cartesian";
	case DASVECSYS_CYL:     return "cylindrical";
	case DASVECSYS_SPH:     return "spherical";
	case DASVECSYS_CENTRIC: return "centric";
	case DASVECSYS_DETIC:   return "detic";
	case DASVECSYS_GRAPHIC: return "graphic";
	}
	return NULL;
}

uint8_t dasvecsys_id(const char* sSys)
{
	if(sSys == NULL) return DASVECSYS_UNKNOWN;

	/* Prefix matching, because the wire has always accepted "cart" for
	   "cartesian" and streams in the wild use both. */
	if(strncasecmp(sSys, "cart", 4) == 0) return DASVECSYS_CART;
	if(strncasecmp(sSys, "cyl",  3) == 0) return DASVECSYS_CYL;
	if(strncasecmp(sSys, "sph",  3) == 0) return DASVECSYS_SPH;
	if(strncasecmp(sSys, "cent", 4) == 0) return DASVECSYS_CENTRIC;
	if(strncasecmp(sSys, "detic", 5) == 0) return DASVECSYS_DETIC;
	if(strncasecmp(sSys, "graph", 5) == 0) return DASVECSYS_GRAPHIC;

	return DASVECSYS_UNKNOWN;
}

const char* dasvecsys_info(uint8_t uSys)
{
	switch(uSys & DASVECSYS_TYPE_MASK){
	case DASVECSYS_CART:
	return "A standard orthogonal coordinate system. The full component set "
	       "is (x,y,z). Missing components are assumed to be 0.";

	case DASVECSYS_CYL:
	return "An ISO 31-11 standard cylindrical system. The full component set "
	       "is (ρ,φ,z) where ρ is distance to the z-axis, φ is eastward "
	       "angle.  Z is assumed to be 0 if missing, ρ assumed to be 1, in "
	       "the variable's units, if missing.";

	case DASVECSYS_SPH:
	return "An ISO 31-11 standard spherical system. The full component set "
	       "is (r,θ,φ) where r is the radial direction, θ is the colatitude "
	       "(which is 0° at the north pole) and φ is the eastward angle. "
	       "Both θ, φ are assumed to be 0° if missing and r is assumed to "
	       "be 1, in the variable's non-angle units, if missing. If the variable"
	       "only has angle units the assumed radius is dimensionless";

	case DASVECSYS_CENTRIC:
	return "A spherical system measured from the body center, with no "
	       "reference surface.  The full component set is (r, λ, φ) where "
	       "'r' is the radial direction, 'λ' is the eastward longitude and "
	       "'φ' is the latitude, positive towards the pole.  Both 'λ' and 'φ' "
	       "are assumed to be 0° if missing and 'r' is assumed to be 1, in the "
	       "variable's non-angle units, if not specified.  If the variable"
	       "only has angle units the assumed radius is dimensionless";

	case DASVECSYS_DETIC:
	return "An ellipsoidal coordinate system defined with respect to a "
	       "reference surface. Normals from the surface do not intersect "
	       "the origin except at the equator and poles.  The full "
	       "component set is (λ, φ, h) where 'λ' is the EASTWARD longitude, "
	       "'φ' is the latitude of the surface normal through the point and "
	       "'h' is the distance outside the ellipsoid along that normal. "
	       "All of 'λ', 'φ' and 'h' are assumed to be 0 if absent.";

	case DASVECSYS_GRAPHIC:
	return "An ellipsoidal coordinate system differing from detic only in "
	       "the sense of the longitude, which runs WESTWARD.  The component "
	       "order differs as well: the full set is (φ, λ, h), latitude "
	       "FIRST, because a westward longitude in (λ, φ, h) order would "
	       "give a left handed triad.  'φ' is the latitude of the surface "
	       "normal through the point, 'λ' is the westward longitude and 'h' "
	       "is the distance outside the ellipsoid along that normal. "
	       "All of 'φ', 'λ' and 'h' are assumed to be 0 if absent.";
	}
	return NULL;
}

const char* dasvecsys_dirSym(uint8_t uSys, int iDir)
{
	int nSys = uSys & DASVECSYS_TYPE_MASK;
	if((nSys < DASVECSYS_MIN)||(nSys > DASVECSYS_MAX)) return NULL;
	if((iDir < 0)||(iDir > 2)) return NULL;

	return g_aSysSym[nSys][iDir];
}

int8_t dasvecsys_symToDir(uint8_t uSys, const char* sSymbol)
{
	if(sSymbol == NULL) return -1;

	for(int8_t i = 0; i < 3; ++i){
		const char* sHave = dasvecsys_dirSym(uSys, i);
		if((sHave != NULL)&&(strcasecmp(sSymbol, sHave) == 0)) return i;
	}
	return -1;
}

const char* dasvecsys_dirName(uint8_t uSys, int iDir)
{
	int nSys = uSys & DASVECSYS_TYPE_MASK;
	if((nSys < DASVECSYS_MIN)||(nSys > DASVECSYS_MAX)||(iDir < 0)||(iDir > 2))
		return NULL;
	return g_aSysName[nSys][iDir];
}

int8_t dasvecsys_nameToDir(uint8_t uSys, const char* sName)
{
	if(sName == NULL) return -1;

	for(int8_t i = 0; i < 3; ++i){
		const char* sHave = dasvecsys_dirName(uSys, i);
		if((sHave != NULL)&&(strcasecmp(sName, sHave) == 0)) return i;
	}
	return dasvecsys_symToDir(uSys, sName);
}

/* DEFAULT VALUE PER DIRECTION.  A das stream may send FEWER components than a
   system has, and the missing ones take these.  That is deliberate telemetry
   compression, not sloppiness: a two-axis magnetometer, or a particle detector
   sweep in a frame aligned so one component is always zero, ships what it
   measured and nothing else.  A one-component cartesian vector is legal.

   Zero everywhere except a RADIUS, which defaults to 1 in the variable's
   units: a unit direction for an angles-only vector. Detic and graphic have no
   radius and fall through to zero in every slot.

   dasvecsys_info() states these same numbers in prose; edit the two together.
   The ACI location notes once said r=1 while the code said 0. */
double dasvecsys_dirDefault(uint8_t uSys, int iDir)
{
	if(iDir != 0) return 0.0;

	switch(uSys){
	case DASVECSYS_CYL:      /* rho */
	case DASVECSYS_SPH:      /* r   */
	case DASVECSYS_CENTRIC:  /* r   */
		return 1.0;
	}
	return 0.0;             /* cartesian x, and every non-radial slot */
}

/* Every case copies what it needs out of pIn before writing pOut, which is
   what lets the header promise in-place conversion. */
bool dasvecsys_toCart(uint8_t uSys, const double* pIn, double* pOut)
{
	double r, a1, a2;

	switch(uSys){
	case DASVECSYS_CART:
		pOut[0] = pIn[0]; pOut[1] = pIn[1]; pOut[2] = pIn[2];
		return true;

	case DASVECSYS_CYL:                       /* rho, phi, z */
		r  = pIn[0];
		a1 = pIn[1] * VEC_DEG2RAD;
		pOut[0] = r * cos(a1);
		pOut[1] = r * sin(a1);
		pOut[2] = pIn[2];
		return true;

	case DASVECSYS_SPH:                       /* r, colatitude, phi */
		r  = pIn[0];
		a1 = pIn[1] * VEC_DEG2RAD;           /* colatitude from +z */
		a2 = pIn[2] * VEC_DEG2RAD;
		pOut[0] = r * sin(a1) * cos(a2);
		pOut[1] = r * sin(a1) * sin(a2);
		pOut[2] = r * cos(a1);
		return true;

	case DASVECSYS_CENTRIC:                   /* r, phi, latitude */
		r  = pIn[0];
		a1 = pIn[1] * VEC_DEG2RAD;
		a2 = pIn[2] * VEC_DEG2RAD;           /* latitude from the equator */
		pOut[0] = r * cos(a2) * cos(a1);
		pOut[1] = r * cos(a2) * sin(a1);
		pOut[2] = r * sin(a2);
		return true;
	}

	/* Detic and graphic land here: converting them needs the reference
	   ellipsoid, which this signature does not carry. */
	const char* sSys = dasvecsys_name(uSys);
	if(sSys == NULL)
		return daserr_falsef(DASERR_FORM,
			"No kernel-free conversion from component system %hhu to cartesian",
			uSys
		);
	return daserr_falsef(DASERR_FORM,
		"No kernel-free conversion from %s to cartesian; the ellipsoidal "
		"systems are measured against a reference surface, which this "
		"conversion does not take", sSys
	);
}

bool dasvecsys_fromCart(uint8_t uSys, const double* pIn, double* pOut)
{
	double x = pIn[0], y = pIn[1], z = pIn[2];
	double r;

	switch(uSys){
	case DASVECSYS_CART:
		pOut[0] = x; pOut[1] = y; pOut[2] = z;
		return true;

	case DASVECSYS_CYL:
		pOut[0] = sqrt(x*x + y*y);
		pOut[1] = atan2(y, x) * VEC_RAD2DEG;
		pOut[2] = z;
		return true;

	case DASVECSYS_SPH:
		r = sqrt(x*x + y*y + z*z);
		pOut[0] = r;
		pOut[1] = (r > 0.0) ? acos(z / r) * VEC_RAD2DEG : 0.0;  /* colatitude */
		pOut[2] = atan2(y, x) * VEC_RAD2DEG;
		return true;

	case DASVECSYS_CENTRIC:
		r = sqrt(x*x + y*y + z*z);
		pOut[0] = r;
		pOut[1] = atan2(y, x) * VEC_RAD2DEG;
		pOut[2] = (r > 0.0) ? asin(z / r) * VEC_RAD2DEG : 0.0;  /* latitude */
		return true;
	}

	return daserr_falsef(DASERR_FORM,
		"No kernel-free conversion from cartesian to component system %hhu",
		uSys
	);
}

/* ************************************************************************* */
/* The formalism                                                             */

/* A parameter that has a wire spelling is stored in that spelling, even when a
   decoded copy sits beside it for the math to use.  Two reasons, and the
   second is the binding one:

     - encode() and getParam() both become reads rather than reconstructions
     - getParam() therefore needs no scratch buffer, so it never writes to the
       form.  N threads may read one DasVar with no locking, which forbids
       per-object scratch; rendering "0;1;2" on demand would have broken that
       for the sake of eight bytes.  */
typedef struct das_form_vec {
	DasForm base;

	char  sFrame[DASFORM_NAME_SZ];  /* "" when frameless, which is legal */
	char  sSysOrder[16];            /* "" only before validate() and with no
	                                   order given, see _DasFormVec_validate */

	uint8_t uSysType;    /* DAS_VSYS_*, never an ellipsoidal one */
	uint8_t aDirs[3];    /* slot -> canonical direction */

	/* How many of the three slots this variable actually uses.  The count is
	   the VARIABLE's (intern=), so the form cannot know it at construction --
	   validate() is handed the internal shape and is the one place it becomes
	   available.  0 until then, meaning "not yet checked". */
	uint8_t uComps;
} DasFormVec;

static DasForm* _new_DasFormVec_empty(void)
{
	DasFormVec* pThis = (DasFormVec*)calloc(1, sizeof(DasFormVec));
	pThis->base.pVTbl = &DasFormVec_vtable;
	pThis->uSysType   = DASVECSYS_CART;
	pThis->aDirs[0] = 0; pThis->aDirs[1] = 1; pThis->aDirs[2] = 2;
	return &(pThis->base);
}

DasForm* new_DasFormVec(
	const char* sFrame, uint8_t uSysType, const uint8_t* pDirs
){
	/* A RANGE check, not a list of the systems this refuses: everything past
	   DASVECSYS_VEC_MAX either needs an origin or is not geometric at all. */
	if((uSysType < DASVECSYS_MIN)||(uSysType > DASVECSYS_VEC_MAX)){
		daserrf(DASERR_FORM,
			"Component system %hhu is not one a free vector can use.  The "
			"ellipsoidal systems are measured on a body and have no meaning "
			"without an origin; use <ops kind=\"position\">", uSysType
		);
		return NULL;
	}

	DasFormVec* pThis = (DasFormVec*)_new_DasFormVec_empty();
	if(sFrame != NULL)
		strncpy(pThis->sFrame, sFrame, DASFORM_NAME_SZ - 1);
	pThis->uSysType = uSysType;
	if(pDirs != NULL){
		for(int i = 0; i < 3; ++i) pThis->aDirs[i] = pDirs[i];
		/* Spelled now so getParam() has an answer before validate(), which
		   trims it to the real component count */
		_dasform_fmtOrder(pThis->sSysOrder, sizeof(pThis->sSysOrder), pThis->aDirs, 3);
	}
	return &(pThis->base);
}

#define VEC_GET(FN, FIELD) \
	uint8_t FN(const DasForm* pThis){ \
		if(!DasForm_isKind(pThis, DASFORM_VEC)){ \
			daserrf(DASERR_FORM, "Not a vector formalism"); \
			return 0; \
		} \
		return ((const DasFormVec*)pThis)->FIELD; \
	}

VEC_GET(DasFormVec_sysId, uSysType)

const uint8_t* DasFormVec_dirs(const DasForm* pThis)
{
	if(!DasForm_isKind(pThis, DASFORM_VEC)){
		daserrf(DASERR_FORM, "Not a vector formalism");
		return NULL;
	}
	return ((const DasFormVec*)pThis)->aDirs;
}

const char* DasFormVec_frame(const DasForm* pThis)
{
	if(!DasForm_isKind(pThis, DASFORM_VEC)){
		daserrf(DASERR_FORM, "Not a vector formalism");
		return NULL;
	}
	/* "" and NULL both mean frameless, and callers kept getting that wrong
	   when it was a 0 handle, so collapse it to the one testable answer. */
	const char* sFrame = ((const DasFormVec*)pThis)->sFrame;
	return (sFrame[0] == '\0') ? NULL : sFrame;
}

static const char* _DasFormVec_compSym(const DasForm* pThis, int iComp)
{
	if(!DasForm_isKind(pThis, DASFORM_VEC)||(iComp < 0)) return NULL;

	const DasFormVec* pV = (const DasFormVec*)pThis;

	/* uComps bounds this, not the system's three.  A stream may send fewer
	   components than its system defines and mean it -- a two component
	   electric field is measured data, not a truncation -- so naming a third
	   would invent an E_z nobody recorded.  Zero before validate() has run,
	   which answers NULL for everything and is the right answer: a form that
	   has not met its variable does not know what it is describing. */
	if(iComp >= pV->uComps) return NULL;

	return dasvecsys_dirSym(pV->uSysType, pV->aDirs[iComp]);
}

/* --- parameters ---------------------------------------------------------- */

/* "1;0;2": storage slot i holds canonical direction sOrd[2i] */
static das_errcode _DasFormVec_setOrder(DasFormVec* pThis, const char* sOrd)
{
	uint8_t aDir[3] = {0, 1, 2};
	int iComp = 0;
	for(const char* p = sOrd; (*p != '\0')&&(iComp < 3); ++p){
		if((*p >= '0')&&(*p <= '2')){ aDir[iComp] = (uint8_t)(*p - '0'); ++iComp; }
		else if(*p != ';')
			return daserrf(DASERR_FORM, "Bad sysorder token '%s'", sOrd);
	}
	for(int i = 0; i < 3; ++i) pThis->aDirs[i] = aDir[i];
	strncpy(pThis->sSysOrder, sOrd, sizeof(pThis->sSysOrder) - 1);
	return DAS_OKAY;
}

static das_errcode _DasFormVec_setParam(
	DasForm* pBase, const char* sName, const char* sVal
){
	DasFormVec* pThis = (DasFormVec*)pBase;

	if(strcmp(sName, "system") == 0){
		/* dasvecsys_id() knows all six, so the free-vector rule is enforced
		   HERE, by range, the same way new_DasFormVec() does it.  The
		   ellipsoidal arm keeps the porting hint that an author coming from
		   kind="geovec" actually needs. */
		uint8_t uSys = dasvecsys_id(sVal);
		if(uSys == DASVECSYS_UNKNOWN)
			return daserrf(DASERR_FORM,
				"Unknown component system '%s' for kind=\"vector\"; expected "
				"cartesian, cylindrical, spherical or centric", sVal
			);
		if(uSys > DASVECSYS_VEC_MAX)
			return daserrf(DASERR_FORM,
				"Component system '%s' is not available for kind=\"vector\".  "
				"The ellipsoidal systems (detic, graphic) are measured on a "
				"body, so they describe a POSITION -- use "
				"<ops kind=\"position\"> with a body= and a surface=", sVal
			);
		pThis->uSysType = uSys;
		return DAS_OKAY;
	}

	if(strcmp(sName, "sysorder") == 0)
		return _DasFormVec_setOrder(pThis, sVal);

	/* The two parameters that mark a POSITION.  Refusing them by name, with
	   the reason, is worth more than a generic unknown-parameter message.
	   body= gets both readings because pre-3.0 streams put it on vectors to
	   name the frame's center, and an author porting one needs to hear that
	   the frame definition carries that now. */
	if(strcmp(sName, "body") == 0)
		return daserrf(DASERR_FORM,
			"body= names an origin, which makes the values positions rather "
			"than free vectors, use <ops kind=\"position\"> instead."
		);

	if(strcmp(sName, "surface") == 0)
		return daserrf(DASERR_FORM,
			"surface= names an ellipsoid to measure against, use "
			"<ops kind=\"position\"> instead."
		);

	if(strcmp(sName, "frame") == 0){
		strncpy(pThis->sFrame, sVal, DASFORM_NAME_SZ - 1);
		return DAS_OKAY;
	}

	/* A reader that CLAIMS a kind must not skip a misspelling in it.  This is
	   where "sysOrder" gets caught instead of silently producing a wrongly
	   ordered vector. */
	return daserrf(DASERR_FORM,
		"<ops kind=\"vector\"> has no parameter '%s'", sName
	);
}

/* TALKATIVE: system= and sysorder= are stated even at their defaults, since
   the schema cannot carry a default behind an anyAttribute. */
static das_errcode _DasFormVec_encode(
	const DasForm* pBase, DasBuf* pBuf
){
	const DasFormVec* pThis = (const DasFormVec*)pBase;

	das_errcode nRet = DasBuf_puts(pBuf, "      <ops kind=\"vector\"");
	if(nRet != DAS_OKAY) return nRet;

	if(pThis->sFrame[0] != '\0'){
		if((nRet = DasBuf_printf(pBuf, " frame=\"%s\"", pThis->sFrame)) != DAS_OKAY)
			return nRet;
	}
	/* cartesian is the default, so naming it says nothing.  Same reasoning
	   as the ascending sysorder below: emit a parameter only when it
	   differs from what a reader would assume. */
	if(pThis->uSysType != DASVECSYS_CART){
		if((nRet = DasBuf_printf(pBuf, " system=\"%s\"",
		                         dasvecsys_name(pThis->uSysType))) != DAS_OKAY)
			return nRet;
	}

	if((nRet = _dasform_prnOrder(pBuf, pThis->aDirs, pThis->uComps)) != DAS_OKAY)
		return nRet;

	return DasBuf_puts(pBuf, "/>\n");
}

/* Every answer is either stored storage or a static constant, so nothing is
   rendered on demand and nothing is written to the form.  That is what keeps
   a read of a shared DasVar lock-free. */
static das_errcode _DasFormVec_validate(
	DasForm* pBase, int nIntRank, const ptrdiff_t* pIntShape
){
	DasFormVec* pThis = (DasFormVec*)pBase;

	/* One level, one to three components.  A vector with four is not a vector
	   that lost a slot, it is a different thing wearing the name. */
	if(nIntRank != 1)
		return daserrf(DASERR_FORM,
			"A vector is one level of components, but this variable declares "
			"%d internal levels", nIntRank
		);

	if((pIntShape[0] < 1)||(pIntShape[0] > 3))
		return daserrf(DASERR_FORM,
			"A vector has 1 to 3 components, not %zd", pIntShape[0]
		);

	pThis->uComps = (uint8_t)pIntShape[0];

	/* Respell the order now that the count is known.  Before this a two
	   component vector reported sysorder 0;1;2, and one built by
	   new_DasFormVec() with a permuted order reported ascending, since only
	   the wire path ever wrote the spelling. */
	_dasform_fmtOrder(pThis->sSysOrder, sizeof(pThis->sSysOrder), pThis->aDirs, pThis->uComps);
	return DAS_OKAY;
}

static const char* _DasFormVec_getParam(
	const DasForm* pBase, const char* sName, uint8_t* pType
)
{
	const DasFormVec* pThis = (const DasFormVec*)pBase;

	if(strcmp(sName, "frame") == 0){
		if(pType != NULL) *pType = DASPROP_STRING | DASPROP_SINGLE;
		return (pThis->sFrame[0] == '\0') ? NULL : pThis->sFrame;
	}
	if(strcmp(sName, "system") == 0){
		if(pType != NULL) *pType = DASPROP_STRING | DASPROP_SINGLE;
		return dasvecsys_name(pThis->uSysType);
	}
	if(strcmp(sName, "sysorder") == 0){
		if(pType != NULL) *pType = DASPROP_INT | DASPROP_SET;
		return (pThis->sSysOrder[0] == '\0') ? "0;1;2" : pThis->sSysOrder;
	}
	return NULL;
}

static const char* _DasFormVec_paramName(const DasForm* pBase, int iParam)
{
	static const char* aNames[] = {"frame", "system", "sysorder"};
	if((iParam < 0)||(iParam >= 3)) return NULL;
	return aNames[iParam];
}

/* --- presentation -------------------------------------------------------- */

static char* _DasFormVec_prnRun(
	const DasForm* pForm, const uint8_t* pRun, uint32_t nElems,
	das_vt et, char* sBuf, size_t uLen
){
	const DasFormVec* pThis = (const DasFormVec*)pForm;

	int n = _prn_catf(sBuf, uLen, 0, "%s[", dasvecsys_name(pThis->uSysType));

	for(uint32_t u = 0; u < nElems; ++u){
		double d = 0.0;
		if(dasval_convert(et, pRun + u*dasvt_size(et), NULL, DASVT_DOUBLE,
		                      (uint8_t*)&d, NULL, 0) != DAS_OKAY)
			break;
		n = _prn_catf(sBuf, uLen, n, "%s%.6g", (u > 0) ? " " : "", d);
	}
	_prn_catf(sBuf, uLen, n, "]");
	return sBuf;
}

static bool _DasFormVec_pack(
	const DasForm* pBase, const das_operand* pOp, const uint8_t* pRun,
	DasDatum* pOut
){
	if((pOp->nIntRank != 1)||(pOp->aIntShape[0] < 1)||(pOp->aIntShape[0] > 3))
		return daserr_falsef(DASERR_FORM,
			"A vector has 1 to 3 components in one level"
		);

	return DasDatum_wrapElems(
		pOut, pBase, pRun, pOp->nIntRank, pOp->aIntShape, pOp->vtElem,
		pOp->units
	);
}

static das_vt _DasFormVec_datumType(const DasForm* pBase){ return DASVT_COMP; }

static DasForm* _DasFormVec_copy(const DasForm* pBase)
{
	DasFormVec* pCopy = (DasFormVec*)calloc(1, sizeof(DasFormVec));
	memcpy(pCopy, pBase, sizeof(DasFormVec));
	return &(pCopy->base);
}

static void _DasFormVec_release(DasForm* pBase){ free(pBase); }


/* ************************************************************************* */
/* The recipe                                                                */

typedef struct das_binop_vector {
	DasBinOp base;

	das_vt vtL, vtR;
	int    nOp;
	int    nComp;

	bool   bScale;          /* one side is a plain number */
	bool   bVecLeft;
	double rRightScale;     /* unit conversion, addition only */

	/* Storage slot -> canonical direction, per side, so the walk can gather
	   into canonical order before converting. */
	uint8_t  aDirL[3];
	uint8_t  aDirR[3];
	uint8_t  uSysL, uSysR, uSysOut;
	uint8_t  aDirOut[3];

	/* CARTESIAN UNION PATH.  Cartesian components are independent, so two
	   partial vectors add slot-wise with no trip through anything, and the
	   result carries the UNION of the directions present.  x-only plus x-only
	   stays one component on the wire; x-only plus y-only becomes two.  That
	   keeps the stream compression the operands were written with.

	   aSrcL[i] is the source slot in the left operand for result slot i, or
	   VEC_ABSENT when that direction is missing and takes its default. */
	bool   bCartUnion;
	uint8_t  aSrcL[3];
	uint8_t  aSrcR[3];
} DasBinOpVector;

#define VEC_ABSENT 0xFF

static bool _vec_gather(
	const uint8_t* pRun, das_vt et, size_t uSz, int nComp,
	const uint8_t* pDirs, double* pOut
){
	pOut[0] = pOut[1] = pOut[2] = 0.0;
	for(int i = 0; i < nComp; ++i){
		double d;
		if(dasval_convert(et, pRun + i*uSz, NULL, DASVT_DOUBLE, (uint8_t*)&d,
		                      NULL, 0) != DAS_OKAY)
			return false;
		pOut[pDirs[i]] = d;
	}
	return true;
}

static bool _DasBinOpVector_apply(
	const DasBinOp* pOp, const uint8_t* pLRun, const uint8_t* pRRun, uint8_t* pOutRun
){
	const DasBinOpVector* pThis = (const DasBinOpVector*)pOp;

	size_t uL   = dasvt_size(pThis->vtL);
	size_t uR   = dasvt_size(pThis->vtR);
	size_t uOut = dasvt_size(pOp->vtOut);

	/* --- vector times a plain number ------------------------------------ */
	if(pThis->bScale){
		const uint8_t* pVec = pThis->bVecLeft ? pLRun : pRRun;
		const uint8_t* pNum = pThis->bVecLeft ? pRRun : pLRun;
		das_vt vtVec = pThis->bVecLeft ? pThis->vtL : pThis->vtR;
		das_vt vtNum = pThis->bVecLeft ? pThis->vtR : pThis->vtL;
		size_t uVec = pThis->bVecLeft ? uL : uR;

		/* Scaling is magnitude only, so it acts on the radial component of a
		   curvilinear vector and on every component of a cartesian one.
		   Angles must NOT be scaled -- that would rotate the vector. */
		int nScale = (pThis->uSysL == DASVECSYS_CART) ? pThis->nComp : 1;

		for(int i = 0; i < pThis->nComp; ++i){
			if(i >= nScale){
				/* an angle: carry it through untouched */
				if(dasval_convert(vtVec, pVec + i*uVec, NULL, pOp->vtOut,
				                      pOutRun + i*uOut, NULL, 0) != DAS_OKAY)
					return false;
				continue;
			}
			das_errcode nRet = pThis->bVecLeft
				? dasval_binOp(pThis->nOp, vtVec, pVec + i*uVec,
				                  vtNum, pNum, pOp->vtOut, pOutRun + i*uOut)
				: dasval_binOp(pThis->nOp, vtNum, pNum,
				                  vtVec, pVec + i*uVec, pOp->vtOut, pOutRun + i*uOut);
			if(nRet != DAS_OKAY) return false;
		}
		return true;
	}

	/* --- cartesian plus cartesian, slot-wise --------------------------- */
	if(pThis->bCartUnion){
		for(int i = 0; i < pThis->nComp; ++i){
			double rL = 0.0, rR = 0.0;   /* every cartesian default is zero */

			if((pThis->aSrcL[i] != VEC_ABSENT)&&
			   (dasval_convert(pThis->vtL, pLRun + pThis->aSrcL[i]*uL, NULL,
			                       DASVT_DOUBLE, (uint8_t*)&rL, NULL, 0) != DAS_OKAY))
				return false;

			if((pThis->aSrcR[i] != VEC_ABSENT)&&
			   (dasval_convert(pThis->vtR, pRRun + pThis->aSrcR[i]*uR, NULL,
			                       DASVT_DOUBLE, (uint8_t*)&rR, NULL, 0) != DAS_OKAY))
				return false;

			rR *= pThis->rRightScale;
			double d = (pThis->nOp == DASOP_SUB) ? (rL - rR) : (rL + rR);

			if(dasval_convert(DASVT_DOUBLE, (const uint8_t*)&d, NULL, pOp->vtOut,
			                      pOutRun + i*uOut, NULL, 0) != DAS_OKAY)
				return false;
		}
		return true;
	}

	/* --- anything curvilinear: through cartesian and back --------------- */
	double aL[3], aR[3], aLc[3], aRc[3], aSum[3], aOut[3];

	if(!_vec_gather(pLRun, pThis->vtL, uL, pThis->nComp, pThis->aDirL, aL))
		return false;
	if(!_vec_gather(pRRun, pThis->vtR, uR, pThis->nComp, pThis->aDirR, aR))
		return false;

	/* Addition is only defined on cartesian components, so both sides go
	   through cartesian and the result comes back in the LEFT operand's
	   system.  Returning a representation neither operand used would be
	   surprising, and the left side names the result everywhere else. */
	if(!dasvecsys_toCart(pThis->uSysL, aL, aLc)) return false;
	if(!dasvecsys_toCart(pThis->uSysR, aR, aRc)) return false;

	for(int i = 0; i < 3; ++i){
		double rRight = aRc[i] * pThis->rRightScale;
		aSum[i] = (pThis->nOp == DASOP_SUB) ? (aLc[i] - rRight)
		                                    : (aLc[i] + rRight);
	}

	if(!dasvecsys_fromCart(pThis->uSysOut, aSum, aOut)) return false;

	for(int i = 0; i < pThis->nComp; ++i){
		double d = aOut[pThis->aDirOut[i]];
		if(dasval_convert(DASVT_DOUBLE, (const uint8_t*)&d, NULL, pOp->vtOut,
		                      pOutRun + i*uOut, NULL, 0) != DAS_OKAY)
			return false;
	}
	return true;
}

static void _DasBinOpVector_release(DasBinOp* pOp)
{
	del_DasForm(pOp->pForm);
	free(pOp);
}

static const DasBinOp_VTbl g_vtblVector = { _DasBinOpVector_apply, _DasBinOpVector_release };


/* ************************************************************************* */
/* Dispatch                                                                  */

static int _vector_comps(const das_operand* pOp)
{
	if((pOp->nIntRank != 1)||(pOp->aIntShape[0] < 1)||(pOp->aIntShape[0] > 3)){
		daserrf(DASERR_FORM, "A vector has 1 to 3 components in one level");
		return 0;
	}
	return (int)pOp->aIntShape[0];
}

/* Vector scaled by a plain number.  Claimed by vector in BOTH orderings,
   because linear may not learn what a vector is. */
static das_binop_stat _vector_scale(
	const das_operand* pVec, const das_operand* pNum, int nOp, bool bVecLeft,
	DasBinOp** ppOut
){
	const DasFormVec* pV = (const DasFormVec*)pVec->pForm;

	if(pNum->nIntRank != 0)
		return REFUSE("Scaling a vector needs a single number, not a run");

	if((nOp != DASOP_MUL)&&(nOp != DASOP_DIV))
		return REFUSE("A vector and a plain number combine under '*' or '/', "
		              "not '%s'", dasop_name(nOp, NULL));

	if((nOp == DASOP_DIV)&&!bVecLeft)
		return REFUSE("Dividing a number by a vector is not defined");

	int nComp = _vector_comps(pVec);
	if(nComp == 0) return dbsRefuse;

	DasBinOpVector* pRes = (DasBinOpVector*)calloc(1, sizeof(DasBinOpVector));
	pRes->base.pVTbl = &g_vtblVector;
	pRes->base.nRef  = 1;

	pRes->vtL = bVecLeft ? pVec->vtElem : pNum->vtElem;
	pRes->vtR = bVecLeft ? pNum->vtElem : pVec->vtElem;
	pRes->nOp      = nOp;
	pRes->nComp    = nComp;
	pRes->bScale   = true;
	pRes->bVecLeft = bVecLeft;
	pRes->uSysL    = pV->uSysType;
	pRes->rRightScale = 1.0;

	pRes->base.units = (nOp == DASOP_MUL)
		? DasUnits_mul(pVec->units, pNum->units)
		: DasUnits_div(pVec->units, pNum->units);

	/* Magnitude changes; frame, system and order do not */
	pRes->base.pForm = new_DasFormVec(
		pV->sFrame, pV->uSysType, pV->aDirs
	);
	pRes->base.vtOut        = dasvt_merge(pRes->vtL, nOp, pRes->vtR);
	pRes->base.nIntRank     = 1;
	pRes->base.aIntShape[0] = nComp;

	*ppOut = &(pRes->base);
	return dbsOkay;
}

static das_binop_stat _DasFormVec_binOpLeft(
	const DasForm* pBase, const das_operand* pL, int nOp,
	const das_operand* pR, DasBinOp** ppOut
){
	const DasFormVec* pThis = (const DasFormVec*)pBase;

	if(DasForm_isKind(pR->pForm, DASFORM_LIN))
		return _vector_scale(pL, pR, nOp, true, ppOut);

	if(!DasForm_isKind(pR->pForm, DASFORM_VEC)) return dbsDecline;

	const DasFormVec* pRv = (const DasFormVec*)pR->pForm;

	/* '*' between two vectors is genuinely ambiguous -- dot, cross, or
	   elementwise are three different answers -- so it is refused rather than
	   guessed.  Named products get their own operators when they arrive. */
	if((nOp != DASOP_ADD)&&(nOp != DASOP_SUB))
		return REFUSE("'%s' between two vectors is ambiguous (dot? cross?); "
		              "only addition and subtraction are defined",
		              dasop_name(nOp, NULL));

	/* THIS is where a frame mismatch fails loud.  Two vectors in different
	   frames have no sum until one is rotated, and adding the components
	   anyway would produce a confident wrong answer. */
	/* Case-INSENSITIVE, because SPICE resolves frame names that way and a
	   stream that varies the case of "IAU_EARTH" must not be refused for it. */
	if(strcasecmp(pThis->sFrame, pRv->sFrame) != 0){
		return REFUSE("Can not combine vectors in different frames, '%s' and "
		              "'%s'; rotate one first",
		              (pThis->sFrame[0] != '\0') ? pThis->sFrame : "(frameless)",
		              (pRv->sFrame[0]   != '\0') ? pRv->sFrame   : "(frameless)");
	}

	int nCompL = _vector_comps(pL);
	int nCompR = _vector_comps(pR);
	if((nCompL == 0)||(nCompR == 0)) return dbsRefuse;

	/* Cartesian components are independent, so partial vectors add slot-wise
	   and the result carries the UNION of the directions present.  Anything
	   curvilinear must go through cartesian, which is undefined on a partial
	   vector, so those need all three. */
	bool bBothCart = (pThis->uSysType == DASVECSYS_CART)&&
	                 (pRv->uSysType   == DASVECSYS_CART);

	if(!bBothCart && ((nCompL != 3)||(nCompR != 3)))
		return REFUSE("Only cartesian vectors may be partial; converting "
		              "between component systems needs all three components, "
		              "have %d and %d", nCompL, nCompR);

	int nComp = (nCompL > nCompR) ? nCompL : nCompR;

	double rRightScale = 1.0;
	if(pL->units != pR->units){
		if(!DasUnits_canConvert(pR->units, pL->units))
			return REFUSE("Can not combine vectors in %s and %s",
			              DasUnits_toStr(pL->units), DasUnits_toStr(pR->units));
		rRightScale = DasUnits_convert(1.0, pR->units, pL->units);
	}

	DasBinOpVector* pRes = (DasBinOpVector*)calloc(1, sizeof(DasBinOpVector));
	pRes->base.pVTbl = &g_vtblVector;
	pRes->base.nRef  = 1;

	pRes->vtL   = pL->vtElem;
	pRes->vtR   = pR->vtElem;
	pRes->nOp   = nOp;
	pRes->nComp = nComp;
	pRes->rRightScale = rRightScale;

	pRes->uSysL   = pThis->uSysType;
	pRes->uSysR   = pRv->uSysType;
	pRes->uSysOut = pThis->uSysType;
	for(int i = 0; i < 3; ++i){
		pRes->aDirL[i]   = pThis->aDirs[i];
		pRes->aDirR[i]   = pRv->aDirs[i];
		pRes->aDirOut[i] = pThis->aDirs[i];
	}

	uint8_t aOutDirs[3];
	for(int i = 0; i < 3; ++i) aOutDirs[i] = pThis->aDirs[i];

	if(bBothCart){
		/* Which canonical directions does each side actually carry? */
		uint8_t aFromL[3] = {VEC_ABSENT, VEC_ABSENT, VEC_ABSENT};
		uint8_t aFromR[3] = {VEC_ABSENT, VEC_ABSENT, VEC_ABSENT};
		for(int i = 0; i < nCompL; ++i) aFromL[pRes->aDirL[i]] = (uint8_t)i;
		for(int i = 0; i < nCompR; ++i) aFromR[pRes->aDirR[i]] = (uint8_t)i;

		/* The result carries their UNION, in ascending canonical order.  A
		   direction neither side sends is simply not in the result: adding two
		   x-only vectors keeps one component on the wire rather than padding
		   out to three zeros nobody measured. */
		uint8_t aOutDir[3] = {0, 0, 0};
		nComp = 0;
		for(int iDir = 0; iDir < 3; ++iDir){
			if((aFromL[iDir] == VEC_ABSENT)&&(aFromR[iDir] == VEC_ABSENT))
				continue;
			pRes->aSrcL[nComp] = aFromL[iDir];
			pRes->aSrcR[nComp] = aFromR[iDir];
			aOutDir[nComp] = (uint8_t)iDir;
			++nComp;
		}
		for(int i = 0; i < 3; ++i) aOutDirs[i] = aOutDir[i];
		pRes->bCartUnion = true;
		pRes->nComp = nComp;
	}

	pRes->base.units = pL->units;
	pRes->base.pForm = new_DasFormVec(
		pThis->sFrame, pThis->uSysType, aOutDirs
	);
	pRes->base.vtOut        = dasvt_merge(
		pL->vtElem, nOp, (rRightScale != 1.0) ? DASVT_DOUBLE : pR->vtElem
	);
	pRes->base.nIntRank     = 1;
	pRes->base.aIntShape[0] = nComp;

	*ppOut = &(pRes->base);
	return dbsOkay;
}

/* number * vector.  Claimed HERE rather than in form_lin.c: linear sits at
   the bottom of the knowledge graph and must not learn what a vector is.  The
   operands are NOT reordered, so this hook and the left one are two separately
   stated rules, not one commuted. */
static das_binop_stat _DasFormVec_binOpRight(
	const DasForm* pBase, const das_operand* pL, int nOp,
	const das_operand* pR, DasBinOp** ppOut
){
	if(!DasForm_isKind(pL->pForm, DASFORM_LIN)) return dbsDecline;

	return _vector_scale(pR, pL, nOp, false, ppOut);
}

const DasFormVTable DasFormVec_vtable = {
	"vector",
	_new_DasFormVec_empty,
	_DasFormVec_setParam,
	_DasFormVec_validate,
	_DasFormVec_getParam,
	_DasFormVec_paramName,
	_DasFormVec_encode,
	_DasFormVec_pack,
	_DasFormVec_datumType,
	_DasFormVec_prnRun,
	_DasFormVec_compSym,
	_DasFormVec_binOpLeft,
	_DasFormVec_binOpRight,
	_DasFormVec_copy,
	_DasFormVec_release
};
