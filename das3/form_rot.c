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

/* The rotation formalism.
 *
 * Written before form.c exists, as the top-down spec.  Rotation is the worst
 * case on every axis: it changes the item shape (3;3 times 3 gives 3), it
 * changes a context binding (the result is in a different frame), it does not
 * commute, and it has to reject a wrong partner.  So whatever this file needs
 * is what DasForm has to provide.
 *
 * Note what is NOT included: var.h.  A form is handed das_operand
 * snapshots and never reaches up.  Nor gen_p.h -- forms compute,
 * variables walk.
 *
 * Wire:
 *
 *   <composite semantic="real" intern="3;3" index="*">
 *     <ops kind="rotation" from="TS2_TSCS" to="GEI2000"/>
 *     <packet numItems="9" itemBytes="8" encoding="LEreal"/>
 *   </composite>
 *
 *   <composite semantic="real" intern="4" index="*">
 *     <ops kind="rotation" from="TS2_TSCS" to="GEI2000" system="quaternion"
 *          sysorder="1;2;3;0"/>
 *     <packet numItems="4" itemBytes="8" encoding="LEreal"/>
 *   </composite>
 *
 * Defined pairings, all under DASOP_MUL:
 *
 *   rotation * vector    -> vector,   the frame moves from= to to=
 *   rotation * rotation  -> rotation, R2 * R1 composes right to left
 *
 * Absent on purpose: vector * rotation.  It is not defined, no hook claims
 * it, and it therefore fails loud instead of quietly commuting into something
 * that looks like an answer.
 */

#define _POSIX_C_SOURCE 200112L

#include <string.h>
#ifndef _WIN32
#include <strings.h>
#else
#define strcasecmp _stricmp
#define strncasecmp _strnicmp
#endif
#include <stdio.h>
#include <stdlib.h>

#include "util.h"
#include "value.h"
#include "units.h"
#include "oper.h"
#include "buffer.h"

#include "form_vec.h"
#include "form.h"
#include "form_vec.h"
#include "form_rot.h"
#include "info_p.h"
#include "form_p.h"

/* Refusing is not declining.  A decline is silent and means "ask the other
   operand"; a refusal means "this pairing is mine and it is illegal", and the
   message has to name the actual problem rather than the generic miss. */
#define REFUSE(...) (daserrf(DASERR_FORM, __VA_ARGS__), dbsRefuse)

/* Local sugar over dasval_convert(), the library's range checked cast.  A
   contraction is not element-wise, so it cannot use a shared run kernel; what
   it needs is only to get values into and out of double.  No new element API. */
static bool _toDbl(das_vt vt, const uint8_t* p, double* pOut)
{
	return dasval_convert(
		vt, p, NULL, DASVT_DOUBLE, (uint8_t*)pOut, NULL, 0
	) == DAS_OKAY;
}

static bool _fromDbl(das_vt vt, double d, uint8_t* pOut)
{
	return dasval_convert(
		DASVT_DOUBLE, (const uint8_t*)&d, NULL, vt, pOut, NULL, 0
	) == DAS_OKAY;
}

/* ************************************************************************* */
/* The formalism                                                             */

/* The two representations.  A form always holds one of them: matrix is what a
   stream gets by saying nothing, and validate() then checks that intern= is
   the shape the stated system calls for.  The shape never picks the system.
   Reading quaternion out of a four element run would be the library deciding
   what a producer meant, and a producer who meant it can say so in one word.

   Internal to this file.  Nothing outside needs to turn one of these names
   into a code; a client asking what it is holding reads system= back through
   DasForm_param(). */
#define ROTSYS_UNKNOWN 0     /* only ever _rotsys_id() refusing a name */
#define ROTSYS_MATRIX  1
#define ROTSYS_QUAT    2

static const char* _rotsys_str(uint8_t uSys)
{
	switch(uSys){
	case ROTSYS_MATRIX: return "matrix";
	case ROTSYS_QUAT:   return "quaternion";
	}
	return NULL;
}

static uint8_t _rotsys_id(const char* sSys)
{
	if(sSys == NULL) return ROTSYS_UNKNOWN;

	/* Prefix matching, the courtesy dasvecsys_id() extends to "cart". */
	if(strncasecmp(sSys, "matrix", 6) == 0) return ROTSYS_MATRIX;
	if(strncasecmp(sSys, "quat",   4) == 0) return ROTSYS_QUAT;

	return ROTSYS_UNKNOWN;
}

/* How many elements a representation carries.  This is what sysorder= must
   list in full and what validate() holds intern= against. */
static uint8_t _rotsys_elems(uint8_t uSys)
{
	return (uSys == ROTSYS_QUAT) ? DASFORMROT_QUAT : DASFORMROT_MATRIX;
}

/* The SHAPE is not stored here.  A matrix is intern="3;3" and a quaternion is
   intern="4"; both are the variable's declared shape and arrive in the
   das_operand.  Storing it twice is how the two drift.  system= is a different
   fact -- which representation, not how many numbers -- and it is stored. */
typedef struct das_form_rotate {
	DasForm base;

	char sFrom[DASFORM_NAME_SZ];   /* "" until bound */
	char sTo[DASFORM_NAME_SZ];

	/* Set by the constructor and never unknown after it.  This field is the
	   library's single answer to "matrix or quaternion"; the shape is checked
	   against it, and nothing re-derives it from a set of extents that some
	   caller happened to pass in. */
	uint8_t uSysType;

	/* Storage slot -> canonical element, sysorder= as read.  Ascending until a
	   stream says otherwise.  uOrderLen is how many entries the stream listed,
	   0 for none; it is held against the system's count at validate() rather
	   than here because system= and sysorder= may arrive in either order. */
	uint8_t aOrder[DASFORMROT_MATRIX];
	uint8_t uOrderLen;
	char  sSysOrder[32];           /* the wire spelling, "" when ascending */
} DasFormRot;

int DasFormRot_sysId(const DasForm* pThis)
{
	if(!DasForm_isKind(pThis, DASFORM_ROT)){
		daserrf(DASERR_FORM, "Not a rotation formalism");
		return 0;
	}

	switch(((const DasFormRot*)pThis)->uSysType){
	case ROTSYS_MATRIX: return DASFORMROT_MATRIX;
	case ROTSYS_QUAT:   return DASFORMROT_QUAT;
	}
	return 0;
}

/* Keyed by the public element counts, the only rotation codes a client holds.
   The text states the canonical order, so it describes values a reader has
   put in that order and not what a sysorder= stream has on the wire. */
const char* dasrotsys_info(int nSysId)
{
	switch(nSysId){
	case DASFORMROT_MATRIX:
	return "A 3 by 3 rotation matrix. The full element set is "
	       "(xx,xy,xz,yx,yy,yz,zx,zy,zz), row by row, where the first letter "
	       "is an axis of the 'to' frame and the second an axis of the 'from' "
	       "frame. Multiplying the matrix into a column of cartesian "
	       "components in the 'from' frame gives the components in the 'to' "
	       "frame, and the transpose is the inverse rotation. The elements "
	       "are dimensionless and none may be missing.";
	case DASFORMROT_QUAT:
	return "A unit quaternion. The full element set is (w,x,y,z), the scalar "
	       "first as in SPICE. With v the cartesian components of a vector "
	       "in the 'from' frame, taken as a quaternion of scalar 0, its "
	       "components in the 'to' frame are q v q*, and the conjugate q* is "
	       "the inverse rotation. The elements are dimensionless and none "
	       "may be missing.";
	}
	return NULL;
}

/* Bindings compare by HANDLE, so the math never needs a name.  A name is
   wanted only to serialize or to explain a refusal, and the table arrives as
   an argument from whoever is doing that. */
static const char* _rot_frameName(const char* sFrame)
{
	return ((sFrame == NULL)||(sFrame[0] == '\0')) ? "(unbound)" : sFrame;
}

/* ------------------------------------------------------------------------- */

static DasForm* _new_DasFormRot_empty(void)
{
	DasFormRot* pThis = (DasFormRot*)calloc(1, sizeof(DasFormRot));
	pThis->base.pVTbl   = &DasFormRot_vtable;

	/* Here and not in new_DasFormRot(), so that the reader's path through
	   the vtable factory gets the default too.  A rotation is never in the
	   unknown state, which is what lets everything else read uSysType without
	   asking whether it has been settled yet. */
	pThis->uSysType = ROTSYS_MATRIX;
	for(uint8_t u = 0; u < DASFORMROT_MATRIX; ++u) pThis->aOrder[u] = u;
	return &(pThis->base);
}

DasForm* new_DasFormRot(const char* sFrom, const char* sTo)
{
	DasFormRot* pThis = (DasFormRot*)_new_DasFormRot_empty();
	if(sFrom != NULL) strncpy(pThis->sFrom, sFrom, DASFORM_NAME_SZ - 1);
	if(sTo   != NULL) strncpy(pThis->sTo,   sTo,   DASFORM_NAME_SZ - 1);
	return &(pThis->base);
}

const char* DasFormRot_fromFrame(const DasForm* pThis)
{
	if(!DasForm_isKind(pThis, DASFORM_ROT)){
		daserrf(DASERR_FORM, "Not a rotation formalism");
		return NULL;
	}
	return ((const DasFormRot*)pThis)->sFrom;
}

const char* DasFormRot_toFrame(const DasForm* pThis)
{
	if(!DasForm_isKind(pThis, DASFORM_ROT)){
		daserrf(DASERR_FORM, "Not a rotation formalism");
		return NULL;
	}
	return ((const DasFormRot*)pThis)->sTo;
}

/* Slots drawn from [0-8], one entry per element and each element once.  The
   count is not checked here: which count is right depends on system=, and
   that may not have arrived yet.  validate() settles it. */
static das_errcode _DasFormRot_setOrder(DasFormRot* pThis, const char* sOrd)
{
	uint8_t aOrder[DASFORMROT_MATRIX];
	bool  aSeen[DASFORMROT_MATRIX] = {false};
	int   nLen = 0;

	for(const char* p = sOrd; *p != '\0'; ++p){
		if((*p >= '0')&&(*p <= '8')){
			if(nLen >= DASFORMROT_MATRIX)
				return daserrf(DASERR_FORM,
					"sysorder=\"%s\" lists more than %d elements, no rotation "
					"has that many", sOrd, DASFORMROT_MATRIX
				);
			uint8_t u = (uint8_t)(*p - '0');
			if(aSeen[u])
				return daserrf(DASERR_FORM,
					"sysorder=\"%s\" places element %hhu twice", sOrd, u
				);
			aSeen[u] = true;
			aOrder[nLen++] = u;
		}
		else if(*p != ';')
			return daserrf(DASERR_FORM, "Bad sysorder token '%s'", sOrd);
	}

	if(nLen == 0)
		return daserrf(DASERR_FORM,
			"sysorder=\"%s\" on <ops kind=\"rotation\"> places nothing", sOrd
		);

	for(int i = 0; i < nLen; ++i) pThis->aOrder[i] = aOrder[i];
	for(int i = nLen; i < DASFORMROT_MATRIX; ++i) pThis->aOrder[i] = (uint8_t)i;
	pThis->uOrderLen = (uint8_t)nLen;
	strncpy(pThis->sSysOrder, sOrd, sizeof(pThis->sSysOrder) - 1);
	return DAS_OKAY;
}

static das_errcode _DasFormRot_setParam(
	DasForm* pBase, const char* sName, const char* sVal
){
	DasFormRot* pThis = (DasFormRot*)pBase;

	if(strcmp(sName, "sysorder") == 0)
		return _DasFormRot_setOrder(pThis, sVal);

	if(strcmp(sName, "system") == 0){
		uint8_t uSys = _rotsys_id(sVal);
		if(uSys == ROTSYS_UNKNOWN)
			return daserrf(DASERR_FORM,
				"Unknown component system '%s' for kind=\"rotation\"; expected "
				"matrix or quaternion", sVal
			);
		pThis->uSysType = uSys;
		return DAS_OKAY;
	}

	char* sDest = NULL;
	if(strcmp(sName, "from") == 0)     sDest = pThis->sFrom;
	else if(strcmp(sName, "to") == 0)  sDest = pThis->sTo;
	else return daserrf(DASERR_FORM,
		"<ops kind=\"rotation\"> has no parameter '%s'", sName
	);

	strncpy(sDest, sVal, DASFORM_NAME_SZ - 1);
	return DAS_OKAY;
}

static das_errcode _DasFormRot_encode(
	const DasForm* pBase, DasBuf* pBuf
){
	const DasFormRot* pThis = (const DasFormRot*)pBase;

	if((pThis->sFrom[0] == '\0')||(pThis->sTo[0] == '\0'))
		return daserrf(DASERR_FORM,
			"A rotation can not be written without both of its frames"
		);

	das_errcode nRet = DasBuf_printf(pBuf,
		"      <ops kind=\"rotation\" from=\"%s\" to=\"%s\"",
		_rot_frameName(pThis->sFrom), _rot_frameName(pThis->sTo)
	);
	if(nRet != DAS_OKAY) return nRet;

	/* Matrix is the default, so naming it says nothing.  Same reasoning as
	   cartesian on a vector: emit a parameter only when it differs from what
	   a reader would assume.  _dasform_prnOrder applies the same rule to
	   sysorder= and stays silent for ascending. */
	if(pThis->uSysType != ROTSYS_MATRIX){
		nRet = DasBuf_printf(pBuf, " system=\"%s\"", _rotsys_str(pThis->uSysType));
		if(nRet != DAS_OKAY) return nRet;
	}

	nRet = _dasform_prnOrder(pBuf, pThis->aOrder, _rotsys_elems(pThis->uSysType));
	if(nRet != DAS_OKAY) return nRet;

	return DasBuf_puts(pBuf, "/>\n");
}

/* A rotation is 9 values (a 3;3 matrix) or 4 (a quaternion), and system= has
   already said which.  All that is left is to hold the declared shape up
   against the declared system, which is why this cannot live in the factory:
   the form is built before the variable that carries the extents. */
static das_errcode _DasFormRot_validate(
	DasForm* pBase, int nIntRank, const ptrdiff_t* pIntShape
){
	const DasFormRot* pThis = (const DasFormRot*)pBase;

	if((pThis->sFrom[0] == '\0')||(pThis->sTo[0] == '\0'))
		return daserrf(DASERR_FORM,
			"<ops kind=\"rotation\"> needs both from= and to=; a rotation that "
			"does not say which frames it maps between cannot be applied"
		);

	for(int i = 0; i < nIntRank; ++i)
		if(pIntShape[i] < 1) return DAS_OKAY;   /* ragged: not checkable here */

	/* The shape the stated system calls for.  Rank counts as much as the
	   elements do, and will count for more the day a 2;2 lands: four numbers
	   in one level is a quaternion, four in two levels is a matrix.

	   Only the full count.  A vector may omit components because each absent
	   one has a default; no rotation element has one, so a three element
	   quaternion (the scalar implied by unit length) is refused rather than
	   reconstructed.  A v3.1 stream may take that up. */
	bool bFits = (pThis->uSysType == ROTSYS_MATRIX)
		? ((nIntRank == 2)&&(pIntShape[0] == 3)&&(pIntShape[1] == 3))
		: ((nIntRank == 1)&&(pIntShape[0] == DASFORMROT_QUAT));

	/* The tail is for the producer who never wrote system= at all and is
	   reading "matrix" here for the first time.  Anyone who did write it
	   already knows, so they are spared the lecture. */
	if(!bFits)
		return daserrf(DASERR_FORM,
			"<ops kind=\"rotation\"> is a %s, so this variable needs "
			"intern=\"%s\", but it declares another shape.%s",
			_rotsys_str(pThis->uSysType),
			(pThis->uSysType == ROTSYS_MATRIX) ? "3;3" : "4",
			(pThis->uSysType == ROTSYS_MATRIX)
				? "  Rotations are matrices unless system= says otherwise" : ""
		);

	/* sysorder= is a permutation of the system's elements, so its length is
	   the system's count and nothing else.  Checked here and not in setParam
	   because system= may have arrived after it. */
	uint8_t uElems = _rotsys_elems(pThis->uSysType);
	if(pThis->uOrderLen != 0){
		if(pThis->uOrderLen != uElems)
			return daserrf(DASERR_FORM,
				"sysorder=\"%s\" places %hhu elements but a %s has %hhu.  Every "
				"element must be placed; a rotation missing one is not a rotation",
				pThis->sSysOrder, pThis->uOrderLen, _rotsys_str(pThis->uSysType),
				uElems
			);
		for(uint8_t u = 0; u < uElems; ++u)
			if(pThis->aOrder[u] >= uElems)
				return daserrf(DASERR_FORM,
					"sysorder=\"%s\" names element %hhu, a %s has elements 0 to %hhu",
					pThis->sSysOrder, pThis->aOrder[u], _rotsys_str(pThis->uSysType),
					(uint8_t)(uElems - 1)
				);
	}

	return DAS_OKAY;
}

static const char* _DasFormRot_getParam(
	const DasForm* pBase, const char* sName, uint8_t* pType
)
{
	const DasFormRot* pThis = (const DasFormRot*)pBase;

	if(strcmp(sName, "from") == 0){
		if(pType != NULL) *pType = DASPROP_STRING | DASPROP_SINGLE;
		return (pThis->sFrom[0] == '\0') ? NULL : pThis->sFrom;
	}
	if(strcmp(sName, "to") == 0){
		if(pType != NULL) *pType = DASPROP_STRING | DASPROP_SINGLE;
		return (pThis->sTo[0] == '\0') ? NULL : pThis->sTo;
	}
	if(strcmp(sName, "system") == 0){
		if(pType != NULL) *pType = DASPROP_STRING | DASPROP_SINGLE;
		return _rotsys_str(pThis->uSysType);
	}
	if(strcmp(sName, "sysorder") == 0){
		if(pType != NULL) *pType = DASPROP_INT | DASPROP_SET;
		if(pThis->sSysOrder[0] != '\0') return pThis->sSysOrder;
		return (pThis->uSysType == ROTSYS_QUAT) ? "0;1;2;3" : "0;1;2;3;4;5;6;7;8";
	}

	return NULL;
}

static const char* _DasFormRot_paramName(const DasForm* pBase, int iParam)
{
	static const char* aNames[] = {"from", "to", "system", "sysorder"};
	if((iParam < 0)||(iParam >= 4)) return NULL;
	return aNames[iParam];
}

/* No new das_vt.  A rotation datum is the generic box: a form pointer
   plus the run it describes.  If every formalism had to add a das_vt,
   adding one would touch value.c, datum.c and thirty switch sites instead of
   nothing, and this layer would have failed here first. */
/* How a rotation datum renders.  Handed to DasDatum_wrapElems so datum.c can print
   one without ever learning what a rotation is. */
static char* _DasFormRot_prnRun(
	const DasForm* pForm, const uint8_t* pRun, uint32_t nElems,
	das_vt et, char* sBuf, size_t uLen
){
	int n = _prn_catf(sBuf, uLen, 0, "rotation[");
	for(uint32_t u = 0; u < nElems; ++u){
		double d;
		if(!_toDbl(et, pRun + u*dasvt_size(et), &d)) break;
		n = _prn_catf(sBuf, uLen, n, "%s%.6g", (u > 0) ? " " : "", d);
	}
	_prn_catf(sBuf, uLen, n, "]");
	return sBuf;
}

static bool _DasFormRot_pack(
	const DasForm* pBase, const das_operand* pOp, const uint8_t* pRun,
	DasDatum* pOut
){
	int nElems = DasFormRot_sysId(pOp->pForm);
	if(nElems == 0) return false;

	/* The layout call already settled which of the two shapes this is, so the
	   operand's declared extents are not consulted again here. */
	ptrdiff_t aShape[2];
	int nRank;
	if(nElems == DASFORMROT_MATRIX){ nRank = 2; aShape[0] = 3; aShape[1] = 3; }
	else                    { nRank = 1; aShape[0] = nElems; }

	return DasDatum_wrapElems(
		pOut, pBase, pRun, nRank, aShape, pOp->vtElem, pOp->units
	);
}

static das_vt _DasFormRot_datumType(const DasForm* pBase){ return DASVT_COMP; }

/* A rotation always produces a vector in canonical cartesian order. */
static const uint8_t g_aRotAsc[3] = {0, 1, 2};

/* THE CANONICAL ORDER.  das2C stores the last index fastest everywhere -- C
   order, what numpy calls order='C' -- so canonical slot 3r+c is row r column
   c and the nine read xx, xy, xz, yx, yy, yz, zx, zy, zz.

   Row is the output component and column is the input one: _DasBinOpRotVec_apply()
   computes out[r] from R[3r+c]*v[c].  So the first letter names a to= axis and
   the second a from= axis, and reading the two backwards applies the inverse
   rotation.

   A producer whose instrument hands it the other layout does not have to
   transpose on the way out.  It says so with sysorder=, the same way a vector
   does: column-then-row storage is sysorder="0;3;6;1;4;7;2;5;8".  Raw bytes go
   out the door and the reader does the walking. */
static const char* g_aRotSym[9] = {
	"xx", "xy", "xz",
	"yx", "yy", "yz",
	"zx", "zy", "zz"
};

/* Canonical quaternion order is SPICE's: the scalar first, then the vector
   part.  Most attitude packages store the scalar last, and a stream that does
   says so with sysorder="1;2;3;0" rather than shuffling on the way out. */
static const char* g_aQuatSym[4] = { "w", "x", "y", "z" };

/* Storage order: the symbol for slot i is the canonical element sysorder=
   placed there.  Bounded by the system's count, and by validate() having
   refused any order that names an element the system does not have; the
   second guard is for a form that has not met its variable yet. */
static const char* _DasFormRot_compSym(const DasForm* pThis, int iComp)
{
	if(!DasForm_isKind(pThis, DASFORM_ROT)||(iComp < 0)) return NULL;

	const DasFormRot* pR = (const DasFormRot*)pThis;
	uint8_t uElems = _rotsys_elems(pR->uSysType);
	if(iComp >= uElems) return NULL;

	uint8_t uCanon = pR->aOrder[iComp];
	if(uCanon >= uElems) return NULL;

	return (pR->uSysType == ROTSYS_QUAT) ? g_aQuatSym[uCanon] : g_aRotSym[uCanon];
}

static DasForm* _DasFormRot_copy(const DasForm* pBase)
{
	DasFormRot* pCopy = (DasFormRot*)calloc(1, sizeof(DasFormRot));
	memcpy(pCopy, pBase, sizeof(DasFormRot));
	return &(pCopy->base);
}

static void _DasFormRot_release(DasForm* pBase){ free(pBase); }


/* ************************************************************************* */
/* Recipe: rotation * vector -> vector                                       */

typedef struct das_binop_rotvec {
	DasBinOp base;

	das_vt vtRot;      /* how each side stores its cells; the result */
	das_vt vtVec;      /* type is base.vtOut                        */

	/* storage slot -> canonical direction, for the operand vector.  The
	   result is written canonical, which is why the result form's dirs are
	   0;1;2 rather than the operand's order. */
	uint8_t aVecDirs[3];

	/* storage slot -> canonical element, for the matrix; its sysorder= */
	uint8_t aRotOrder[DASFORMROT_MATRIX];
} DasBinOpRotVec;

static bool _DasBinOpRotVec_apply(
	const DasBinOp* pOp, const uint8_t* pLRun, const uint8_t* pRRun, uint8_t* pOutRun
){
	const DasBinOpRotVec* pThis = (const DasBinOpRotVec*)pOp;

	size_t uRotSz = dasvt_size(pThis->vtRot);
	size_t uVecSz = dasvt_size(pThis->vtVec);
	size_t uOutSz = dasvt_size(pOp->vtOut);

	double R[9], v[3];

	/* gather to canonical row major: storage slot i holds element aRotOrder[i] */
	for(int i = 0; i < 9; ++i)
		if(!_toDbl(pThis->vtRot, pLRun + i*uRotSz, R + pThis->aRotOrder[i]))
			return false;

	/* gather to canonical x,y,z: storage slot i holds direction aVecDirs[i] */
	for(int i = 0; i < 3; ++i)
		if(!_toDbl(pThis->vtVec, pRRun + i*uVecSz, v + pThis->aVecDirs[i]))
			return false;

	for(int r = 0; r < 3; ++r){
		double d = R[r*3 + 0]*v[0] + R[r*3 + 1]*v[1] + R[r*3 + 2]*v[2];
		if(!_fromDbl(pOp->vtOut, d, pOutRun + r*uOutSz))
			return false;
	}
	return true;
}

static void _DasBinOpRotVec_release(DasBinOp* pOp)
{
	del_DasForm(pOp->pForm);
	free(pOp);
}

static const DasBinOp_VTbl g_vtblRotVec = { _DasBinOpRotVec_apply, _DasBinOpRotVec_release };

static das_binop_stat _DasFormRot_onVec(
	const DasFormRot* pThis, const das_operand* pRot,
	const das_operand* pVec,    DasBinOp** ppOut
){
	if(DasFormRot_sysId(pRot->pForm) != DASFORMROT_MATRIX)
		return REFUSE("Applying a quaternion to a vector is not implemented; "
		              "supply the rotation as a 3;3 matrix");

	uint8_t uSys = DasFormVec_sysId(pVec->pForm);
	if(uSys != DASVECSYS_CART)
		return REFUSE("A rotation matrix acts on cartesian components, the "
		              "vector is stored as %s", dasvecsys_name(uSys));

	if((pVec->nIntRank != 1)||(pVec->aIntShape[0] != 3))
		return REFUSE("A 3;3 rotation needs a three component vector");

	/* THIS is where a frame mismatch fails loud, and it is why the recipe is
	   resolved from the formalisms rather than guessed at by the walker. */
	const char* sVecFrame = DasFormVec_frame(pVec->pForm);
	if(strcasecmp(_rot_frameName(pThis->sFrom), _rot_frameName(sVecFrame)) != 0)
		return REFUSE("This rotation starts in frame '%s', the vector is in '%s'",
			_rot_frameName(pThis->sFrom), _rot_frameName(sVecFrame)
		);

	if(!DasUnits_canMerge(pRot->units, DASOP_MUL, pVec->units))
		return REFUSE("Can not multiply units '%s' by '%s'",
		              DasUnits_toStr(pRot->units), DasUnits_toStr(pVec->units));

	if(pRot->units != DASUNITS_DIMENSIONLESS)
		return REFUSE("A rotation matrix is dimensionless, this one is in '%s'",
		              DasUnits_toStr(pRot->units));

	DasBinOpRotVec* pRes = (DasBinOpRotVec*)calloc(1, sizeof(DasBinOpRotVec));
	pRes->base.pVTbl   = &g_vtblRotVec;
	pRes->base.nRef = 1;

	pRes->vtRot = pRot->vtElem;
	pRes->vtVec = pVec->vtElem;

	const uint8_t* pDirs = DasFormVec_dirs(pVec->pForm);
	for(int i = 0; i < 3; ++i) pRes->aVecDirs[i] = pDirs[i];
	for(int i = 0; i < DASFORMROT_MATRIX; ++i) pRes->aRotOrder[i] = pThis->aOrder[i];

	/* Everything the walker will read, settled once, right here. */
	pRes->base.units        = DasUnits_mul(pRot->units, pVec->units);
	pRes->base.vtOut        = dasvt_merge(pRot->vtElem, DASOP_MUL, pVec->vtElem);
	pRes->base.nIntRank     = 1;
	pRes->base.aIntShape[0] = 3;
	pRes->base.pForm = new_DasFormVec(pThis->sTo, DASVECSYS_CART, g_aRotAsc);

	*ppOut = &(pRes->base);
	return dbsOkay;
}


/* ************************************************************************* */
/* Recipe: rotation * rotation -> rotation                                   */

typedef struct das_binop_rotrot {
	DasBinOp base;
	das_vt vtL;
	das_vt vtR;

	/* storage slot -> canonical element, each side's sysorder=.  The product
	   is written canonical; its form is built fresh and says nothing else. */
	uint8_t aLOrder[DASFORMROT_MATRIX];
	uint8_t aROrder[DASFORMROT_MATRIX];
} DasBinOpRotRot;

static bool _DasBinOpRotRot_apply(
	const DasBinOp* pOp, const uint8_t* pLRun, const uint8_t* pRRun, uint8_t* pOutRun
){
	const DasBinOpRotRot* pThis = (const DasBinOpRotRot*)pOp;

	size_t uLSz   = dasvt_size(pThis->vtL);
	size_t uRSz   = dasvt_size(pThis->vtR);
	size_t uOutSz = dasvt_size(pOp->vtOut);

	double L[9], R[9];
	for(int i = 0; i < 9; ++i){
		if(!_toDbl(pThis->vtL, pLRun + i*uLSz, L + pThis->aLOrder[i])) return false;
		if(!_toDbl(pThis->vtR, pRRun + i*uRSz, R + pThis->aROrder[i])) return false;
	}

	for(int r = 0; r < 3; ++r){
		for(int c = 0; c < 3; ++c){
			double d = L[r*3 + 0]*R[0*3 + c]
			         + L[r*3 + 1]*R[1*3 + c]
			         + L[r*3 + 2]*R[2*3 + c];
			if(!_fromDbl(pOp->vtOut, d, pOutRun + (r*3 + c)*uOutSz))
				return false;
		}
	}
	return true;
}

static void _DasBinOpRotRot_release(DasBinOp* pOp)
{
	del_DasForm(pOp->pForm);
	free(pOp);
}

static const DasBinOp_VTbl g_vtblRotRot = { _DasBinOpRotRot_apply, _DasBinOpRotRot_release };

static das_binop_stat _DasFormRot_onRot(
	const DasFormRot* pThis, const das_operand* pL,
	const das_operand* pR,      DasBinOp** ppOut
){
	const DasFormRot* pRight = (const DasFormRot*)pR->pForm;

	if((DasFormRot_sysId(pL->pForm) != DASFORMROT_MATRIX)||(DasFormRot_sysId(pR->pForm) != DASFORMROT_MATRIX))
		return REFUSE("Composing quaternions is not implemented; supply both "
		              "rotations as 3;3 matrices");

	/* R2 * R1 reads right to left: R1 runs first, so R1's destination has to
	   be R2's origin. */
	if(strcasecmp(pThis->sFrom, pRight->sTo) != 0)
		return REFUSE("Can not compose: the right rotation lands in '%s' but "
		              "the left one starts in '%s'",
			_rot_frameName(pRight->sTo),
			_rot_frameName(pThis->sFrom)
		);

	DasBinOpRotRot* pRes = (DasBinOpRotRot*)calloc(1, sizeof(DasBinOpRotRot));
	pRes->base.pVTbl   = &g_vtblRotRot;
	pRes->base.nRef = 1;

	pRes->vtL = pL->vtElem;
	pRes->vtR = pR->vtElem;
	for(int i = 0; i < DASFORMROT_MATRIX; ++i){
		pRes->aLOrder[i] = pThis->aOrder[i];
		pRes->aROrder[i] = pRight->aOrder[i];
	}

	pRes->base.units        = DASUNITS_DIMENSIONLESS;
	pRes->base.vtOut        = dasvt_merge(pL->vtElem, DASOP_MUL, pR->vtElem);
	pRes->base.nIntRank     = 2;
	pRes->base.aIntShape[0] = 3;
	pRes->base.aIntShape[1] = 3;
	pRes->base.pForm = new_DasFormRot(pRight->sFrom, pThis->sTo);

	*ppOut = &(pRes->base);
	return dbsOkay;
}


/* ************************************************************************* */
/* Dispatch                                                                  */

static das_binop_stat _DasFormRot_binOpLeft(
	const DasForm* pBase, const das_operand* pL, int nOp,
	const das_operand* pR, DasBinOp** ppOut
){
	const DasFormRot* pThis = (const DasFormRot*)pBase;

	/* Adding rotations is meaningless, not merely unimplemented */
	if(nOp != DASOP_MUL) return dbsDecline;

	if(pR->pForm->pVTbl == &DasFormVec_vtable)
		return _DasFormRot_onVec(pThis, pL, pR, ppOut);

	if(DasForm_isKind(pR->pForm, DASFORM_ROT))
		return _DasFormRot_onRot(pThis, pL, pR, ppOut);

	return dbsDecline;
}

/* No binOpRight.  Nothing is defined with a rotation on the RIGHT: v * R is
   not R * v, and a NULL slot is how that stays true.  If geovec's binOpLeft
   declines and this hook does not exist, new_DasVarBin fails loud, which is
   the correct answer. */

const DasFormVTable DasFormRot_vtable = {
	"rotation",
	_new_DasFormRot_empty,
	_DasFormRot_setParam,
	_DasFormRot_validate,
	_DasFormRot_getParam,
	_DasFormRot_paramName,
	_DasFormRot_encode,
	_DasFormRot_pack,
	_DasFormRot_datumType,
	_DasFormRot_prnRun,
	_DasFormRot_compSym,
	_DasFormRot_binOpLeft,
	NULL,             /* binOpRight */
	_DasFormRot_copy,
	_DasFormRot_release
};
