/* Copyright (C) 2017-2024 Chris Piker <chris-piker@uiowa.edu>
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

#define _POSIX_C_SOURCE 200112L

#include <ctype.h>
#include <stdbool.h>
#include <string.h>
#include <limits.h>
#ifndef _WIN32
#include <strings.h>
#else
#define strcasecmp _stricmp
#endif
#include <assert.h>

#include "util.h"
#include "datset_p.h"
#include "utf8.h"
#include "log.h"
#include "info_p.h"
#include "gen_p.h"
#include "dim_p.h"
#include "var_p.h"

/* ************************************************************************* */
/* Dataset Inspection Functions */

const char* DasDs_group(const DasDs* pThis){ return pThis->sGroupId; }

const char* DasDs_name(const DasDs* pThis){ return pThis->sId; }

const char* DasDs_plot(const DasDs* pThis){ return pThis->sPlot; }

int DasDs_rank(const DasDs* pThis){ return pThis->nRank; }

size_t DasDs_numArys(const DasDs* pThis){ return pThis->uArrays; }

DasAry* DasDs_aryAt(const DasDs* pThis, size_t uIdx)
{
	return (uIdx < pThis->uArrays) ? pThis->lArrays[uIdx] : NULL;
}

size_t DasDs_numCodecs(const DasDs* pThis){ return pThis->uCodecs; }

DasCodec* DasDs_codecAt(const DasDs* pThis, size_t uIdx)
{
	return (uIdx < pThis->uCodecs) ? pThis->lCodecs + uIdx : NULL;
}

/* 0 is never a legal count, the DASENC_ITEM_* flags are negative */
int DasDs_codecItemsAt(const DasDs* pThis, size_t uIdx)
{
	return (uIdx < pThis->uCodecs) ? pThis->lItems[uIdx] : 0;
}

size_t DasDs_numDims(const DasDs* pThis, das_dimtype vt){
	size_t uDims = 0;
	for(size_t u = 0; u < pThis->uDims; ++u){
		if(pThis->lDims[u]->dtype == vt) ++uDims;
	}
	return uDims;
}

DasDim* DasDs_physDim(DasDs* pThis, const char* sId, das_dimtype dmt)
{
	const char* sDimId = NULL;
	for(size_t u = 0; u < pThis->uDims; ++u){
		if(pThis->lDims[u]->dtype != dmt)
			continue;

		sDimId = DasDim_name(pThis->lDims[u]);
		if(strcasecmp(sId, sDimId) == 0) 
			return pThis->lDims[u];
	}
	return NULL;
}

DasDim* DasDs_dimAt(DasDs* pThis, size_t idx, das_dimtype dmt)
{
	size_t uTypeIdx = 0;
	for(size_t u = 0; u < pThis->uDims; ++u){
		if(pThis->lDims[u]->dtype == dmt){
			if(uTypeIdx == idx) return pThis->lDims[u];
			else ++uTypeIdx;
		}
	}
	return NULL;
}

DasDim* DasDs_dim(DasDs* pThis, const char* sId)
{
	const char* sDimId = NULL;
	for(size_t u = 0; u < pThis->uDims; ++u){
		sDimId = DasDim_name(pThis->lDims[u]);
		if(strcasecmp(sId, sDimId) == 0) return pThis->lDims[u];
	}
	return NULL;
	
}

void DasDs_cacheShape(DasDs* pThis, bool bCache)
{
	/* Capture on the off -> on transition only, DasDs_shape() reads the
	   cache once _dynamic is false */
	if(pThis->_dynamic && bCache) DasDs_shape(pThis, pThis->_shape);

	pThis->_dynamic = !bCache;
}


int DasDs_shape(const DasDs* pThis, ptrdiff_t* pShape)
{
	/* If cached, just return the value captured by DasDs_cacheShape() */
	if(! pThis->_dynamic ){
		memcpy(pShape, pThis->_shape, sizeof(ptrdiff_t)*DASIDX_MAX);
		return pThis->nRank;
	}
	
	for(int i = 0; i < pThis->nRank; ++i) pShape[i] = DASIDX_UNUSED;

	/* Find out my current shape.  Ask all the dimensions their shape.
	 * Since this can be an instantaneous question during data flow, respond 
	 * back with the smallest set (union) of all the dimension's shapes */

	DasDim* pDim = NULL;
	int nDimRank = 0;
	size_t uDim = 0;
	ptrdiff_t aShape[DASIDX_MAX];
	
	for(uDim = 0; uDim < pThis->uDims; ++uDim){
		pDim = pThis->lDims[uDim];
		nDimRank = DasDim_shape(pDim, aShape);
		
		if(nDimRank > pThis->nRank){
			daserrf(
				DASERR_DS, "Dimension rank consistancy check failure.  Dimension "
				"%s (%s) of dataset %s, is rank %d, must be at most rank %d for consistancy", 
				pDim->sId, pDim->sDim, pThis->sId, nDimRank, pThis->nRank
				);
			return 0;
		}
		
		dasshape_merge(pThis->nRank, pShape, aShape);
	}
	return pThis->nRank;
}

ptrdiff_t DasDs_lengthIn(const DasDs* pThis, int nIdx, ptrdiff_t* pAddr)
{
	
	int nLengthIn = DASIDX_UNUSED;
	int nVarLenIn = DASIDX_UNUSED;
	
	/* The simple function below fails if only a REFERENCE and OFFSET are
	 * specified but not the CENTER variable */
	
	const DasDim* pDim = NULL;
	for(int i = 0; i < pThis->uDims; ++i){
		pDim = pThis->lDims[i];
		nVarLenIn = DasDim_lengthIn(pDim, nIdx, pAddr);
		
		nLengthIn = dasshape_mergeLen(nLengthIn, nVarLenIn);
	}
	return nLengthIn;
}

bool DasDs_cubicCoords(const DasDs* pThis,  const DasDim** pCoords)
{
	ptrdiff_t aDsShape[DASIDX_MAX] = DASIDX_INIT_UNUSED;
	int nRank = DasDs_shape(pThis, aDsShape);

	for(int i = 0; i < nRank; ++i){  /* For each index... */

		bool bGotIt = false;
		for(int c = 0; c < pThis->uDims; ++c){  /* for each coordinate */

			const DasDim* pCoord = pThis->lDims[c];

			if(pCoord->dtype != DASDIMTYPE_COORD) continue;

			bool bUsed = false;           /* See if already used for lower index*/
			for(int j = 0; j < i; ++j){
				if(pCoords[j] == pCoord)
					bUsed = true;
			}
			if(bUsed) continue;

			if(DasDim_isDegenerate(pCoord, i)) 
				continue;  /* Doesn't depend on this idx */

			/* make sure it depends only on this index */
			bool bOnlyMe = true;
			for(int j = 0; j < nRank; ++j){
				if(j == i) continue;

				if(! DasDim_isDegenerate(pCoord, j)){
					bOnlyMe = false;
					break;
				}
			}
			if(!bOnlyMe)
				continue;
			
			pCoords[i] = pCoord;
			bGotIt = true;
			break;
		}

		if(!bGotIt) return false;
	}
	return true;
}

/* ************************************************************************* */
/* Post-Construction sub-item addition */

das_errcode DasDs_addAry(DasDs* pThis, DasAry* pAry)
{
	/* Codecs and variables find their arrays here by id, so an id must name
	   exactly one array */
	if(pAry == NULL)
		return daserrf(DASERR_DS, "NULL array for dataset %s", pThis->sId);
	for(size_t u = 0; u < pThis->uArrays; ++u){
		if(pThis->lArrays[u] == pAry)
			return daserrf(DASERR_DS, "Array %s is already in dataset %s",
				DasAry_id(pAry), pThis->sId
			);
		if(strcmp(DasAry_id(pThis->lArrays[u]), DasAry_id(pAry)) == 0)
			return daserrf(DASERR_DS, "Dataset %s already has an array with id %s",
				pThis->sId, DasAry_id(pAry)
			);
	}

	if(pThis->uSzArrays < (pThis->uArrays + 1)){
		DasAry** pNew = NULL;
		size_t uNew = pThis->uSzArrays * 2;
		if( (pNew = (DasAry**)calloc(uNew, sizeof(void*))) == NULL) return DASERR_DS;

		if(pThis->uArrays > 0)
			memcpy(pNew, pThis->lArrays, pThis->uArrays * sizeof(void*));

		/* Only the heap buffer is mine to release, aArrays is inside me */
		if(pThis->lArrays != pThis->aArrays)
			free(pThis->lArrays);

		pThis->lArrays = pNew;
		pThis->uSzArrays = uNew;
	}
	/* Adds a reference, like every other call that keeps a pointer to a
	   refcounted object.  The caller still owns the one it made and releases
	   it when done; a failure above leaves that reference untouched. */
	pThis->lArrays[pThis->uArrays] = pAry;
	inc_DasAry(pAry);
	pThis->uArrays += 1;
	return DAS_OKAY;
}

DasAry* DasDs_ary(DasDs* pThis, const char* sAryId)
{
	for(size_t u = 0; u < pThis->uArrays; ++u){
		if(strcmp(DasAry_id(pThis->lArrays[u]), sAryId) == 0){
			return pThis->lArrays[u];
		}
	}
	return NULL;
}

size_t DasDs_memOwned(const DasDs* pThis)
{
	size_t uSize = 0;
	for(size_t u = 0; u < pThis->uArrays; ++u){
		uSize += DasAry_memOwned(pThis->lArrays[u]);
	}
	return uSize;
}


size_t DasDs_memUsed(const DasDs* pThis)
{
	size_t uSize = 0;
	for(size_t u = 0; u < pThis->uArrays; ++u){
		uSize += DasAry_memUsed(pThis->lArrays[u]);
	}
	return uSize;
}

size_t DasDs_memIndexed(const DasDs* pThis)
{
	size_t uSize = 0;
	for(size_t u = 0; u < pThis->uArrays; ++u){
		uSize += DasAry_memIndexed(pThis->lArrays[u]);
	}
	return uSize;	
}



das_errcode DasDs_addDim(DasDs* pThis, DasDim* pDim)
{
	/* Since function maps mask off any un-used indices and since
	 * Variables can have internal structure beyond those needed for
	 * correlation, and since vars can be completely static! I guess
	 * there is nothing to check here other than that all dependent
	 * variables in the span are also owned by this dataset and that
	 * all arrays are also owned by this dataset.
	 */
	size_t v = 0;
	
	if(pDim->dtype == DASDIMTYPE_UNK)
		return daserrf(DASERR_DS, "Can't add a dimension of type ANY to dataset %s", pThis->sId);
		
	
	/* Make sure that I don't already have a dimension with this name */
	for(v = 0; v < pThis->uDims; ++v){
		if(strcmp(pThis->lDims[v]->sId, pDim->sId) == 0)
			return daserrf(DASERR_DS, 
				"A dimension named %s already exists in dataset %s", pDim->sId, pThis->sId
			);
	}
	
	/* Going to remove direct coordinate references for now */
	
	/* 
	bool bInSet = false;
	size_t u = 0; 
	if(pDim->dtype == DATA_DIM){
		bInSet = false;
		for(u = 0; u < pDim->uCoords; ++u){
			for(v = 0; v < pThis->uDims; ++v){
				if(pDim->aCoords[u] == pThis->lDims[v]){
					bInSet = true;
					break;
				}
			}
			if(!bInSet){
				daserrf(
					D2ERR_DS, "Data dimension %s depends on coordinate %s which "
					"is not part of dataset %s", pDim->sDim, pDim->aCoords[u]->sId, 
					pThis->sId
				);
				return false;
			}
		}
	}
	 */
	
	/* Deep drill, make sure any pointed to arrays are owned by this dataset... 
	 * 
	 * Actually, punt.  Someone could make a slice dataset with new variables
	 * with reduced function maps that have arrays that belong to someone else.
	 * and that should be okay 
	 *
	 * Tried and reverted 2026-11-02.  Variables are views and computations,
	 * not storage.  A ratio of E (10 x 20) and B (10 x 30) spectra from two
	 * datasets with matching time stamps is a legitimate DasVarBin, and
	 * requiring its arrays in one list would also collide on array ids
	 * ("time", "frequency").  The list is this dataset's STORAGE, what its
	 * codecs serialize; that rule is enforced for codecs only, see
	 * DasDs_updateCodec().
	 */
	
	if(pThis->uSzDims < (pThis->uDims + 1)){
		size_t uNew = pThis->uSzDims * 2;
		DasDim** pNew = (DasDim**) calloc(uNew, sizeof(void*));
		if(pNew == NULL)
			return daserrf(DASERR_DS, "Couldn't allocate space for %zu dimensions", uNew);

		if(pThis->uDims > 0)
			memcpy(pNew, pThis->lDims, pThis->uDims * sizeof(void*));

		/* Only the heap buffer is mine to release, aDims is inside me */
		if(pThis->lDims != pThis->aDims)
			free(pThis->lDims);

		pThis->lDims = pNew;
		pThis->uSzDims = uNew;
	}

	pThis->lDims[pThis->uDims] = pDim;
	pThis->uDims += 1;
	
	pDim->base.parent = &(pThis->base);

	return DAS_OKAY;
}

DasDim* DasDs_makeDim(
    DasDs* pThis, das_dimtype dType, const char* sDim, const char* sId
){
	DasDim* pDim = new_DasDim(sDim, sId, dType, pThis->nRank);
	if(DasDs_addDim(pThis, pDim) != DAS_OKAY){
		del_DasDesc((DasDesc*)pDim);
		return NULL;
	}
	return pDim;
}

/* ************************************************************************* */
/* Codec handling */

/* Most only be triggered at the transition to large, or garbage will be copied in */
static das_errcode _DasDs_codecsGoLarge(DasDs* pThis)
{
	/* Copy over the current codecs */
	size_t uNewSz = DASDS_LOC_ENC_SZ * 2;

	DasCodec* pNewCodecs = (DasCodec*) calloc(uNewSz, sizeof(DasCodec));
	int* pNewItems       = (int*) calloc(uNewSz, sizeof(int));

	/* Commit nothing until both land, else a half-grown dataset would have
	   lCodecs on the heap and lItems still in the small vector */
	if((pNewCodecs == NULL)||(pNewItems == NULL)){
		if(pNewCodecs != NULL) free(pNewCodecs);
		if(pNewItems  != NULL) free(pNewItems);
		return daserrf(DASERR_DS, "Couldn't allocate space for %zu codecs", uNewSz);
	}

	memcpy(pNewCodecs, pThis->aCodecs, DASDS_LOC_ENC_SZ*sizeof(DasCodec));
	memcpy(pNewItems,  pThis->aItems,  DASDS_LOC_ENC_SZ*sizeof(int));

	pThis->lCodecs = pNewCodecs;
	pThis->lItems  = pNewItems;

	pThis->uSzCodecs = uNewSz;
	return DAS_OKAY;
}

static das_errcode _DasDs_codecsGoLarger(DasDs* pThis)
{
	/* We're already using dynamic codec array, now go even bigger */
	size_t uNewSz = pThis->uSzCodecs * 2;

	DasCodec* pNewCodecs = (DasCodec*) calloc(uNewSz, sizeof(DasCodec));
	int* pNewItems       = (int*) calloc(uNewSz, sizeof(int));

	/* Backing out here leaves the old buffers live and the dataset usable */
	if((pNewCodecs == NULL)||(pNewItems == NULL)){
		if(pNewCodecs != NULL) free(pNewCodecs);
		if(pNewItems  != NULL) free(pNewItems);
		return daserrf(DASERR_DS, "Couldn't allocate space for %zu codecs", uNewSz);
	}

	memcpy(pNewCodecs, pThis->lCodecs, pThis->uSzCodecs*sizeof(DasCodec));
	memcpy(pNewItems,  pThis->lItems,  pThis->uSzCodecs*sizeof(int));

	free(pThis->lCodecs);
	free(pThis->lItems);

	pThis->lCodecs = pNewCodecs;
	pThis->lItems  = pNewItems;

	pThis->uSzCodecs = uNewSz;
	return DAS_OKAY;
}

/* Make room for one more codec.  Callers can't tell small-vector from heap and
   shouldn't have to. */
static das_errcode _DasDs_codecsMakeRoom(DasDs* pThis)
{
	if(pThis->uCodecs < pThis->uSzCodecs)
		return DAS_OKAY;

	/* Full.  Where the codecs live now, not how many there are, picks the
	   path; _del_DasDs() decides what to free the same way. */
	if(pThis->lCodecs == pThis->aCodecs)
		return _DasDs_codecsGoLarge(pThis);

	return _DasDs_codecsGoLarger(pThis);
}

/* TODO: Got some copy-pasta in the next three functions, DRY the code out. 
         -cwp 2025-04-03
*/

DasCodec* DasDs_makeFixedCodec(
	DasDs* pThis, const char* sAryId, const char* sSemantic, 
	const char* sEncType, int nItemBytes, int nNumItems, bool bRead
){

	if(_DasDs_codecsMakeRoom(pThis) != DAS_OKAY)
		return NULL;

	/* Find the array with this ID */
	DasAry* pAry = DasDs_ary(pThis, sAryId);
	if(pAry == NULL){
		daserrf(DASERR_DS, "An array with id '%s' was not found", sAryId);
		return NULL;
	}

	DasCodec* pCodec = pThis->lCodecs + pThis->uCodecs;

	das_errcode nRet = init_DasCodec(
		bRead, pCodec, pAry, sSemantic, sEncType, nItemBytes, 0, DasAry_units(pAry), NULL
	);

	if(nRet != DAS_OKAY)
		return NULL;

	pThis->lItems[pThis->uCodecs] = nNumItems;
	pThis->uCodecs += 1;
	
	return pCodec;
}

DasCodec* DasDs_makeStrCodec(
    DasDs* pThis, const char* sAryId, const char* sSemantic, 
    const char* sEncType, int nItemTerm, uint8_t uTerm, int nNumItems,
    bool bRead
){
	if(_DasDs_codecsMakeRoom(pThis) != DAS_OKAY)
		return NULL;

	/* Find the array with this ID */
	DasAry* pAry = DasDs_ary(pThis, sAryId);
	if(pAry == NULL){
		daserrf(DASERR_DS, "An array with id '%s' was not found", sAryId);
		return NULL;
	}

	DasCodec* pCodec = pThis->lCodecs + pThis->uCodecs;

	das_errcode nRet = init_DasCodec(
		bRead, pCodec, pAry, sSemantic, sEncType, nItemTerm, uTerm, DasAry_units(pAry), NULL
	);

	if(nRet != DAS_OKAY)
		return NULL;

	pThis->lItems[pThis->uCodecs] = nNumItems;
	pThis->uCodecs += 1;
	
	return pCodec;
}

DasCodec* DasDs_cloneCodec(
	DasDs* pThis, const char* sAryId, const DasCodec* pOther, int nNumItems,
	bool bRead
){
	if(_DasDs_codecsMakeRoom(pThis) != DAS_OKAY)
		return NULL;

	/* Find the array with this ID */
	const char* _sFindAry = sAryId;
	if((_sFindAry == NULL)||(_sFindAry[0] == '\0'))
		_sFindAry = DasAry_id(pOther->pAry);

	/* Look for the array in this dataset, not the other one */
	DasAry* pAry = DasDs_ary(pThis, _sFindAry);
	if(pAry == NULL){
		daserrf(DASERR_DS, "An array with id '%s' was not found", _sFindAry);
		return NULL;
	}
	
	DasCodec* pDest = pThis->lCodecs + pThis->uCodecs;

	/* TODO: Using internal knowledge of DasCodec here, rework with external
	         functions only! */
	memcpy(pDest, pOther, sizeof(DasCodec));
	DasCodec_postBlit(pDest, pAry);  /* inc's the pAry reference internally */
	if(DasCodec_isReader(pDest) != bRead)
		DasCodec_update(bRead, pDest, NULL, NULL, 0, '\0', NULL, NULL);

	pThis->lItems[pThis->uCodecs] = nNumItems;
	pThis->uCodecs += 1;
	
	return pDest;
}

das_errcode DasDs_updateCodec(
	DasDs* pThis, size_t uIdx, bool bRead, const char* sAryId,
	const char* sEncType, int16_t nItemBytes, uint8_t cSep, DasUnits epoch,
	const char* sOutFmt
){
	if(uIdx >= pThis->uCodecs)
		return daserrf(DASERR_DS, "Dataset %s has no codec %zu", pThis->sId, uIdx);

	/* The id is resolved here, against this dataset's own list, so a codec
	   can never be aimed at an array its dataset does not hold */
	DasAry* pAry = NULL;
	if((sAryId != NULL)&&(sAryId[0] != '\0')){
		if((pAry = DasDs_ary(pThis, sAryId)) == NULL)
			return daserrf(DASERR_DS, "Dataset %s has no array with id '%s'",
				pThis->sId, sAryId
			);
	}

	return DasCodec_update(
		bRead, pThis->lCodecs + uIdx, pAry, sEncType, nItemBytes, cSep, epoch, sOutFmt
	);
}

das_errcode DasDs_recBytes(const DasDs* pThis, int* pBytes)
{
	int nBytesPerPkt = 0;
	for(size_t u = 0; u < pThis->uCodecs; ++u){
		int nValsExpect = DasDs_codecItemsAt(pThis, u);
		int nValSz = DasDs_codecAt(pThis, u)->nBufValSz;

		/* A variable count or a variable width makes the record variable */
		if((nValsExpect < 1)||(nValSz < 1)){
			*pBytes = -1;
			return DAS_OKAY;
		}

		/* Counts come from the stream header, so the sum is checked, not wrapped */
		if(nValsExpect > (INT_MAX - nBytesPerPkt) / nValSz)
			return daserrf(DASERR_DS,
				"Records in dataset %s would be over %d bytes long", pThis->sId, INT_MAX
			);
		nBytesPerPkt += nValSz*nValsExpect;
	}
	*pBytes = nBytesPerPkt;
	return DAS_OKAY;
}

int DasDs_codecFor(
	const DasDs* pThis, const char* sAryId, DasCodec** ppCodec, int* pItems
){
	*ppCodec = NULL;
	*pItems = 0;
	size_t u;
	const DasAry* pFind = NULL;
	for(u = 0; u < pThis->uArrays; ++u){
		if(strcmp(DasAry_id(pThis->lArrays[u]), sAryId) == 0){
			pFind = pThis->lArrays[u];
			break;
		}
	}
	if(pFind == NULL)
		return -daserrf(DASERR_DS, "No array with ID %s present in this dataset", sAryId);

	for( u = 0; u < pThis->uCodecs; u++){
		if(pThis->lCodecs[u].pAry == pFind){
			*ppCodec = &(pThis->lCodecs[u]);
			*pItems = pThis->lItems[u];
			return 1;
		}
	}

	/* Some arrays don't have codecs, maybe because app code didn't 
	   create one yet, or it's a set of header only values */
	daslog_debugf(
		"No codec for array '%s' in dataset '%s (%s)', must be a header only array", 
		sAryId, pThis->sId, pThis->sGroupId
	);
	return 0;
}

/* ************************************************************************* */

/* Append one dimension, indented to nest under the dataset.  Dimensions are
   rendered to a scratch buffer of the exact size first, since the indent is
   inserted while copying. */
static int _DasDs_catDim(const DasDim* pDim, char* sBuf, size_t uLen, int n)
{
	int nDim = DasDim_info(pDim, NULL, 0);
	char* sDim = (char*)malloc(nDim + 1);
	if(sDim == NULL){
		daserrf(DASERR_DS, "Couldn't allocate %d bytes", nDim + 1);
		return -1;
	}
	DasDim_info(pDim, sDim, nDim + 1);

	n = _prn_catIndent(sBuf, uLen, n, sDim, "   ");
	free(sDim);
	return _prn_catf(sBuf, uLen, n, "\n   ");
}

/* The first line of DasDs_info(), and all of DasDs_toStr() */
static int _DasDs_catTitle(const DasDs* pThis, char* sBuf, size_t uLen, int n)
{
	if(pThis->sGroupId[0] != '\0')
		n = _prn_catf(sBuf, uLen, n, "Dataset: '%s' from group '%s'",
			pThis->sId, pThis->sGroupId
		);
	else
		n = _prn_catf(sBuf, uLen, n, "Dataset: '%s'", pThis->sId);
	
	if(pThis->nRank > 0){
		ptrdiff_t aShape[DASIDX_MAX];
		DasDs_shape(pThis, aShape);
		n = _prn_catf(sBuf, uLen, n, " | ");
		n += dasshape_info(aShape, pThis->nRank, pThis->nRank, 
			_prn_at(sBuf, uLen, n), _prn_rem(uLen, n)
		);
	}

	if(pThis->sPlot[0] != '\0')
		n = _prn_catf(sBuf, uLen, n, " | plot %s", pThis->sPlot);
	return n;
}

char* DasDs_toStr(const DasDs* pThis, char* sBuf, size_t uLen)
{
	if(uLen > 0) sBuf[0] = '\0';
	return _prn_fit(sBuf, uLen, _DasDs_catTitle(pThis, sBuf, uLen, 0));
}

int DasDs_info(const DasDs* pThis, char* sBuf, size_t uLen)
{
	if(uLen > 0) sBuf[0] = '\0';
	int n = _DasDs_catTitle(pThis, sBuf, uLen, 0);
	n = _prn_catf(sBuf, uLen, n, "\n");
	
	n += DasDesc_info(
		(DasDesc*)pThis, "   ", _prn_at(sBuf, uLen, n), _prn_rem(uLen, n)
	);

	n = _prn_catf(sBuf, uLen, n, "\n   ");
	
	/* Data first, then coordinates */
	for(int nPass = 0; nPass < 2; ++nPass){
		das_dimtype dt = (nPass == 0) ? DASDIMTYPE_DATA : DASDIMTYPE_COORD;
		for(uint32_t u = 0; u < pThis->uDims; ++u){
			if(pThis->lDims[u]->dtype != dt) continue;
			if((n = _DasDs_catDim(pThis->lDims[u], sBuf, uLen, n)) < 0)
				return -1;
		}
	}
	
	/* Finally the arrays */
	/** TODO: add array info printing */
	
	return n;
}

/* ************************************************************************* */
/* Construction, Destruction, Clearing */

static void _del_DasDs(DasDesc* pDesc){
	DasDs* pThis = (DasDs*)pDesc;
	size_t u;
	
	/* Delete the vars first so that their functions can decrement the
	 * array reference counts */
	for(u = 0; u < pThis->uDims; ++u)
		del_DasDesc((DasDesc*)pThis->lDims[u]);

	/* If I had to go large on dims, free that */
	if(pThis->lDims != pThis->aDims)
		free(pThis->lDims);

	/* Each codec holds a reference on its array (init_DasCodec / addCodecFrom),
	   plus maybe an overflow buffer and codec-extension state.  Release them all;
	   this must cover the small-vector case too, only the heap backing store below
	   is conditionally freed. */
	for(u = 0; u < pThis->uCodecs; ++u)
		fini_DasCodec(pThis->lCodecs + u);

	/* If I had to go large on codecs, free those.  Tested by pointer, as for
	   dims and arrays: at exactly DASDS_LOC_ENC_SZ codecs they still live in
	   the small vector, the move to the heap comes with the next one. */
	if(pThis->lCodecs != pThis->aCodecs)
		free(pThis->lCodecs);
	if(pThis->lItems != pThis->aItems)
		free(pThis->lItems);
	
	/* Now drop the reference count on our arrays */
	for(u = 0; u < pThis->uArrays; ++u)
		dec_DasAry(pThis->lArrays[u]);

	/* If I had to go large on arrays, free that */
	if(pThis->lArrays != pThis->aArrays)
		free(pThis->lArrays);

	DasDesc_freeProps(&(pThis->base));
	free(pThis);
}

size_t DasDs_clearIdx0(DasDs* pThis)
{
	size_t uBytesCleared = 0;
	DasDim* pDim = NULL;
	DasVar* pVar = NULL;
	DasAry* pAry = NULL;

	for(size_t d = 0; d < pThis->uDims; ++d){
		pDim = pThis->lDims[d];
		for(size_t v = 0; v < pDim->uVars; ++v){
			pVar = pDim->aVars[v];
			if(!DasVar_isDegenerate(pVar, 0)){
				if( (pAry = DasVar_ary(pVar)) != NULL){
					uBytesCleared += DasAry_clear(pAry) * DasAry_valSize(pAry);
				}
			}
		}
	}

	return uBytesCleared;
}

DasDs* new_DasDs(
	const char* sId, const char* sGroupId, int nRank
){
	if(!dasid_check(sId)) return NULL;

	/* "" is the null group too, so copies can pass DasDs_group() straight
	   through; the id validator would reject an empty string. */
	if((sGroupId != NULL) && (sGroupId[0] == '\0')) sGroupId = NULL;
	if((sGroupId != NULL) && (!dasid_check(sGroupId))) return NULL;
	if(nRank < 1){
		daserrf(DASERR_DS, "Datasets below rank 1 are not supported");
		return NULL;
	}
	if(nRank > DASIDX_MAX ){
		daserrf(DASERR_DS, "Datasets above rank %d are not currently "
		           "supported, but can be if needed.", DASERR_DS);
		return NULL;
	}

	DasDs* pThis = (DasDs*)calloc(1, sizeof(DasDs));
	if(pThis == NULL){
		daserrf(DASERR_DS, "Couldn't allocate %zu bytes for a new dataset", sizeof(DasDs));
		return NULL;
	}

	DasDesc_init((DasDesc*)pThis, DASDESCTYPE_DS, _del_DasDs);
	
	/* Make sure not to break in middle of utf-8 sequence, start to replace
	 * all the strncpy's in das2 libs with this for safety */
	u8_strncpy(pThis->sId, sId, 64);
	if(sGroupId != NULL) u8_strncpy(pThis->sGroupId, sGroupId, 64);

	pThis->nRank = nRank;
	
	/* All datasets start out as dynamic (or else how would you build one? */
	pThis->_dynamic = true;

	pThis->uSzCodecs = DASDS_LOC_ENC_SZ; /* build in, small vec array */
	pThis->uSzArrays = DASDS_LOC_ARY_SZ;
	pThis->uSzDims   = DASDS_LOC_DIM_SZ;

	/* Point at my internal storage to start */
	pThis->lCodecs = pThis->aCodecs;
	pThis->lItems = pThis->aItems;
	pThis->lArrays = pThis->aArrays;
	pThis->lDims = pThis->aDims;

	return pThis;
}

/* ************************************************************************* */
/* Shallow-on-arrays deep-on-structure copy, the stream-filter work horse */

DasDs* new_DasDs_copy(const DasDs* pThis)
{
	/* A non-const handle is needed for the by-index dim accessor, but nothing
	   below mutates the source. */
	DasDs* pSrc = (DasDs*)pThis;

	DasDs* pOut = new_DasDs(pThis->sId, pThis->sGroupId, pThis->nRank);
	if(pOut == NULL)
		return NULL;

	DasDesc_copyIn((DasDesc*)pOut, (const DasDesc*)pThis);
	DasDs_setPlot(pOut, DasDs_plot(pThis));
	pOut->_dynamic = pThis->_dynamic;

	/* 1. Share the storage arrays.  DasDs_addAry() adds its own reference, and
	      the source dataset keeps the one it already holds, so nothing extra is
	      needed here.  This is handy for data that are just passing through
	      or maybe only need a codec change for output in a different form. */
	for(size_t u = 0; u < pThis->uArrays; ++u){
		if(DasDs_addAry(pOut, pThis->lArrays[u]) != DAS_OKAY)
			goto FAIL;
	}

	/* 2. Copy the dimensions and their variables.  new_DasVar_copy() shares (and
	      ref-counts) the same backing array a variable already points at, so the
	      copied variables read from the shared storage added above. */
	for(int iType = DASDIMTYPE_COORD; iType <= DASDIMTYPE_DATA; ++iType){
		size_t uDims = DasDs_numDims(pThis, iType);
		for(size_t uD = 0; uD < uDims; ++uD){
			DasDim* pDimIn = DasDs_dimAt(pSrc, uD, iType);

			DasDim* pDimOut = DasDs_makeDim(
				pOut, iType, DasDim_physDim(pDimIn), DasDim_name(pDimIn)
			);
			if(pDimOut == NULL)
				goto FAIL;

			DasDesc_copyIn((DasDesc*)pDimOut, (DasDesc*)pDimIn);

			DasDim_setAxesFrom(pDimOut, pDimIn);

			size_t uVars = DasDim_numVars(pDimIn);
			for(size_t uV = 0; uV < uVars; ++uV){
				DasVar* pVarOut = new_DasVar_copy(DasDim_varAt(pDimIn, uV));
				if(pVarOut == NULL)
					goto FAIL;

				if(!DasDim_addVar(pDimOut, DasDim_roleAt(pDimIn, uV), pVarOut)){
					dec_DasVar(pVarOut);
					goto FAIL;
				}
			}
		}
	}

	/* 3. Copy the codecs.  addCodecFrom() re-points each one at the matching
	      array in pOut (found by id) and preserves its read/write mode, so the
	      copy serializes exactly as the original would. */
	for(size_t u = 0; u < pThis->uCodecs; ++u){
		const DasCodec* pCdIn = DasDs_codecAt(pThis, u);
		if(DasDs_cloneCodec(
			pOut, DasAry_id(pCdIn->pAry), pCdIn, pThis->lItems[u],
			DasCodec_isReader(pCdIn)
		) == NULL)
			goto FAIL;
	}

	return pOut;

FAIL:
	del_DasDesc((DasDesc*)pOut);
	return NULL;
}

das_errcode DasDs_replaceAry(DasDs* pThis, const char* sOldId, DasAry* pNew)
{
	/* Locate the slot holding the array to retire */
	size_t uSlot = 0;
	DasAry* pOld = NULL;
	for(uSlot = 0; uSlot < pThis->uArrays; ++uSlot){
		if(strcmp(DasAry_id(pThis->lArrays[uSlot]), sOldId) == 0){
			pOld = pThis->lArrays[uSlot];
			break;
		}
	}
	if(pOld == NULL)
		return daserrf(DASERR_DS, "No array with id '%s' to replace", sOldId);

	/* Ids name exactly one array, see DasDs_addAry() */
	for(size_t u = 0; u < pThis->uArrays; ++u){
		if(u == uSlot) continue;
		if((pThis->lArrays[u] == pNew)||
		   (strcmp(DasAry_id(pThis->lArrays[u]), DasAry_id(pNew)) == 0))
			return daserrf(DASERR_DS, "Dataset %s already has an array with id %s",
				pThis->sId, DasAry_id(pNew)
			);
	}


	/* Re-point every array variable that reads from the old array.  This drops
	   each variable's reference on pOld and takes one on pNew. */
	for(int iType = DASDIMTYPE_COORD; iType <= DASDIMTYPE_DATA; ++iType){
		size_t uDims = DasDs_numDims(pThis, iType);
		for(size_t uD = 0; uD < uDims; ++uD){
			DasDim* pDim = DasDs_dimAt(pThis, uD, iType);
			size_t uVars = DasDim_numVars(pDim);
			for(size_t uV = 0; uV < uVars; ++uV){
				DasVar* pVar = DasDim_varAt(pDim, uV);
				/* a computed variable has no generator; its operands are
				   variables in this same list and get re-pointed on their own */
				if((DasVar_gen(pVar) != NULL) &&
				   (DasGen_type(DasVar_gen(pVar)) == gtArray) &&
				   (DasVar_ary(pVar) == pOld)){
					if(!DasVar_setAry(pVar, pNew))
						return DASERR_DS;
				}
			}
		}
	}

	/* Swap the array list entry: take the list's reference on pNew, drop its
	   reference on pOld.  Any codec still aimed at pOld must be re-aimed by
	   the caller with DasDs_updateCodec(); a codec holds its own ref on its
	   array, so pOld survives here until that happens. */
	inc_DasAry(pNew);
	pThis->lArrays[uSlot] = pNew;
	dec_DasAry(pOld);

	return DAS_OKAY;
}

/* ************************************************************************* */
/* Sending/Reading dataset descriptions to XML */

/* new_DasDs_xml() is in datset_3.c to keep this file from getting so big */


/* The schema's PlotType, xsd: (cartesian2d|cartesian3d|polar|cylindrical|
   spherical)(:movie)?  Kept as a literal list, so a schema change has to be
   mirrored here by hand. */
das_errcode DasDs_setPlot(DasDs* pThis, const char* sPlot)
{
	if((sPlot == NULL)||(sPlot[0] == '\0')){
		pThis->sPlot[0] = '\0';
		return DAS_OKAY;
	}

	static const char* aSpace[] = {
		"cartesian2d", "cartesian3d", "polar", "cylindrical", "spherical", NULL
	};
	for(int i = 0; aSpace[i] != NULL; ++i){
		size_t uLen = strlen(aSpace[i]);
		if(strncmp(sPlot, aSpace[i], uLen) != 0) continue;
		if((sPlot[uLen] == '\0')||(strcmp(sPlot + uLen, ":movie") == 0)){
			strncpy(pThis->sPlot, sPlot, DASDS_PLOT_SZ - 1);
			return DAS_OKAY;
		}
		break;
	}
	return daserrf(DASERR_DS,
		"Invalid plot=\"%s\" for dataset %s; expected cartesian2d, cartesian3d, "
		"polar, cylindrical or spherical, optionally followed by :movie",
		sPlot, pThis->sId
	);
}

/* Saftey check to insure variables and codecs are declared in the same order.
   
   Since a manual creation of codecs and variables can get these out of order
   we need to make sure packet bytes match variable defs, for variables that
   source data from packets anyway. Checked once for headers, not in the hot
   path */
static das_errcode _DasDs_checkCodecOrder(DasDs* pThis)
{
	ptrdiff_t iLast = -1;
	const DasAry* pLastAry = NULL;
	size_t uFound = 0;
	for(int iType = DASDIMTYPE_COORD; iType <= DASDIMTYPE_DATA; ++iType){
		size_t uDims = DasDs_numDims(pThis, iType);
		for(size_t uD = 0; uD < uDims; ++uD){
			const DasDim* pDim = DasDs_dimAt(pThis, uD, iType);
			size_t uVars = DasDim_numVars(pDim);
			for(size_t uV = 0; uV < uVars; ++uV){
				const DasVar* pVar = DasDim_varAt(pDim, uV);
				if((DasVar_gen(pVar) == NULL)||(DasGen_type(DasVar_gen(pVar)) != gtArray))
					continue;
				const DasAry* pAry = DasGen_getArray(DasVar_gen(pVar));

				ptrdiff_t iCodec = -1;
				for(size_t u = 0; u < pThis->uCodecs; ++u)
					if(pThis->lCodecs[u].pAry == pAry){ iCodec = (ptrdiff_t)u; break; }
				if(iCodec < 0) continue;       /* header values, no <packet>    */
				if(iCodec == iLast) continue;  /* two vars sharing one array    */

				if(iCodec < iLast)
					return daserrf(DASERR_DS,
						"Dataset %s: packets would write array '%s' before '%s', "
						"but the header declares them the other way round.  Add "
						"codecs in header order, coordinates before data",
						pThis->sId, DasAry_id(pAry), DasAry_id(pLastAry)
					);
				iLast = iCodec;
				pLastAry = pAry;
				++uFound;
			}
		}
	}
	if(uFound != pThis->uCodecs)
		return daserrf(DASERR_DS,
			"Dataset %s: %zu codecs write packet data but the header declares "
			"only %zu of them", pThis->sId, pThis->uCodecs, uFound
		);
	return DAS_OKAY;
}

/** Encode the descriptive header for a dataset 
 * 
 * This will encode a description of a das dataset suitable for reloading
 * via new_DasDs_xml().  All variables that are degenerate in the
 * first index will have their data written into the header itself.  All
 * other variables will have <packet> elements which specify how data 
 * will be written when dasds_encode_data() is called.
 * 
 * @param pDs A pointer to a dataset object
 * @param pBuf A pointer to a DasBuf object to receive the serialized header.
 * @returns DAS_OKAY if the operation succeeded, a positive error value
 *        otherwise
 */
das_errcode DasDs_encodeHdr(DasDs* pThis, DasBuf* pBuf)
{
	das_errcode nRet = _DasDs_checkCodecOrder(pThis);
	if(nRet != DAS_OKAY) return nRet;
	ptrdiff_t aShape[DASIDX_MAX] = DASIDX_INIT_UNUSED;
	int nRank = DasDs_shape(pThis, aShape);

	/* Check for rank errors.  An index takes its extent from the variables.
	   When none gives it one, only a flag such as DASIDX_UNUSED is left,
	   which is undefined for a dataset index range */
	for(int i = 1; i < nRank; ++i){
		if((aShape[i] < 0) && (aShape[i] != DASIDX_RAGGED))
			return daserrf(DASERR_DS,
				"Dataset %s: no variable gives index %d an extent, so its header "
				"can't be written", DasDs_name(pThis), i
			);
	}

	/* (group, name) is the dataset key, and an empty group is the null group,
	   which joins nothing.  So group= is written only when there is one; a
	   reader treats its absence as the null group, not as group=name. */
	DasBuf_printf(pBuf, "\n<dataset name=\"%s\"", DasDs_name(pThis));
	if(DasDs_group(pThis)[0] != '\0')
		DasBuf_printf(pBuf, " group=\"%s\"", DasDs_group(pThis));
	DasBuf_printf(pBuf, " rank=\"%d\" index=\"", nRank);
	for(int i = 0; i < nRank; ++i){
		if(i > 0) DasBuf_puts(pBuf, ";");
		if((i==0)||(aShape[i] == DASIDX_RAGGED)) DasBuf_puts(pBuf, "*");
		else DasBuf_printf(pBuf, "%td", aShape[i]);
	}
	DasBuf_puts(pBuf, "\"");
	if(pThis->sPlot[0] != '\0')
		DasBuf_printf(pBuf, " plot=\"%s\"", pThis->sPlot);
	DasBuf_puts(pBuf, " >\n");

	if( (nRet = DasDesc_encode3((DasDesc*)pThis, pBuf, "  ")) != 0)
		return nRet;

	/* Now for the coordinates then data */
	for(int iType = DASDIMTYPE_COORD; iType <= DASDIMTYPE_DATA; ++iType){
		size_t uDims = DasDs_numDims(pThis, iType);                   /* All Dimensions */
		for(size_t uD = 0; uD < uDims; ++uD){
			DasDim* pDim = (DasDim*)DasDs_dimAt(pThis, uD, iType); /* All Variables */
			if( (nRet = DasDim_encode(pDim, pBuf)) != 0)
				return nRet;
		}
	}
	
	DasBuf_puts(pBuf, "</dataset>\n");
	return DAS_OKAY;
}

/* ************************************************************************** */
/* Decoding a data packet, using a dataset created by one of the constructors */

/* Parse a ragged run tag "[<idx>|N]" at the front of pBuf.  A variable item-count
   run that is not the last block in a packet is bounded by this tag (the count of
   the external ragged index it closes).  Returns N (>= 0) and sets *pnTagBytes to
   the tag's byte width, or a negative daserrf code on a malformed tag.  The idx
   letter is informational for a single ragged level, so it is read past but not
   yet cross-checked against the index position. */
static int _read_run_tag(const uint8_t* pBuf, int nBufLen, int* pnTagBytes)
{
	if((nBufLen < 4) || (pBuf[0] != '['))
		return -1 * daserrf(DASERR_SERIAL,
			"Expected a ragged run tag '[<idx>|N]' to bound a variable item-count run"
		);

	int iBar = -1, iClose = -1;
	int nScan = (nBufLen < 32) ? nBufLen : 32;   /* a count tag is short */
	for(int i = 1; i < nScan; ++i){
		if(pBuf[i] == '|'){ if(iBar < 0) iBar = i; }
		else if(pBuf[i] == ']'){ iClose = i; break; }
	}
	if((iBar < 1) || (iClose <= iBar))
		return -1 * daserrf(DASERR_SERIAL, "Malformed ragged run tag");

	int nCount = 0;
	for(int i = iBar + 1; i < iClose; ++i){
		if((pBuf[i] < '0') || (pBuf[i] > '9'))
			return -1 * daserrf(DASERR_SERIAL, "Non-digit in ragged run tag count");
		/* The digits are packet data; a wrapped count would go negative and
		   flip the codec into read-to-end mode. */
		if(nCount > (INT_MAX - (pBuf[i] - '0')) / 10)
			return -1 * daserrf(DASERR_SERIAL, "Ragged run tag count is too large");
		nCount = nCount * 10 + (pBuf[i] - '0');
	}
	*pnTagBytes = iClose + 1;
	return nCount;
}

/* Recursively decode a variable-count run bounded by "[idx|N]" run tags. 
   
   Each recursion consumes the run along array index d.  Only a ragged index
   carries a tag -- a fixed extent's count is already declared in the header

   The tag at the inner-most ragged index counts values above it, a tag counts
   the child runs to recurse into.  

   DasAry_markEnd closes each ragged index as its run finishes; a fixed extent
   rolls its parent by count (array.c _newIndexInfo), so it is never marked.

   Internal indices are unknown to this function, it is the responsibility
   of the codec to roll those as needed (for example with vectors).  Typically
   this is handled by having the array object auto-roll fixed internal extents.

   Returns:  bytes consumed from pRaw, or a negative daserrf code. 
   */
static int _decode_ragged_run(
	DasCodec* pCodec, const uint8_t* pRaw, int nBufLen,
	const ptrdiff_t* aShape, int d, int dLast
){
	int nUsed = 0;

	if(aShape[d] >= 0){
		for(ptrdiff_t n = 0; n < aShape[d]; ++n){
			int nSub = _decode_ragged_run(
				pCodec, pRaw + nUsed, nBufLen - nUsed, aShape, d + 1, dLast
			);
			if(nSub < 0)
				return nSub;
			nUsed += nSub;
		}
		return nUsed;
	}

	int nTagBytes = 0;
	int nCount = _read_run_tag(pRaw, nBufLen, &nTagBytes);
	if(nCount < 0)
		return nCount;   /* already a negative daserrf code */

	/* A zero-length run means an element with no children. */
	if(nCount == 0)
		/* NOTE: DasAry -- and the whole DasDs/DasVar/iterator/builder/utility/das2py 
		   chain built on it -- has assumed >= 1 element per sub-run for its entire
		   life.  Allowing zero length runs can only be done in conjunction 
			with a full stack audit. */

		return -1 * daserrf(DASERR_NOTIMP,
			"Zero-length ragged run (count 0 at array index %d) is not supported for "
			"array %s: sub-runs must have >= 1 element (see notes/das3_roadmap.md)",
			d, DasAry_id(pCodec->pAry)
		);

	nUsed = nTagBytes;

	if(d == dLast){
		/* Inner-most ragged index: nCount atoms straight to the codec. */
		int nValsRead = 0;
		int nSubLen = nBufLen - nUsed;
		int nUnread = DasCodec_decode(pCodec, pRaw + nUsed, nSubLen, nCount, &nValsRead);
		if(nUnread < 0)
			return nUnread;   /* negative daserrf from the codec */
		if(nCount != nValsRead)
			return -1 * daserrf(DASERR_SERIAL,
				"Expected %d atoms in a ragged run for array %s but decoded %d",
				nCount, DasAry_id(pCodec->pAry), nValsRead
			);
		nUsed += (nSubLen - nUnread);
	}
	else{
		for(int n = 0; n < nCount; ++n){
			int nSub = _decode_ragged_run(
				pCodec, pRaw + nUsed, nBufLen - nUsed, aShape, d + 1, dLast
			);
			if(nSub < 0)
				return nSub;
			nUsed += nSub;
		}
	}

	DasAry_markEnd(pCodec->pAry, d);
	return nUsed;
}

/* Decode data from a buffer into dataset memory, See docs in datset.h */

das_errcode DasDs_decodeData(DasDs* pThis, DasBuf* pBuf)
{
	if(DasDs_numCodecs(pThis) == 0){
		return daserrf(DASERR_SERIAL, 
			"No decoders are defined for dataset %s in group %s", DasDs_name(pThis), DasDs_group(pThis)
		);
	}

	das_errcode nErr = DAS_OKAY;
	int nUnReadBytes = 0;
	int nSzEncs = (int)DasDs_numCodecs(pThis);
	for(int i = 0; i < nSzEncs; ++i){
		DasCodec* pCodec = DasDs_codecAt(pThis, i);
		size_t uBufLen = 0;
		const uint8_t* pRaw = DasBuf_data(pBuf, &uBufLen);

		if(pRaw == NULL){
			return daserrf(DASERR_SERIAL,
				"Packet buffer is empty, there are no bytes to decode"
			);
		}
		if(uBufLen > 0x7fffffff)
			return daserrf(DASERR_SERIAL, "Packet buffer > signed integer half range, what are you doing?");
		int nBufLen = (int)uBufLen;
		
		/* Encoder returns the number of bytes it didn't read.  Assuming we are
		   doing things right, the last return from the last encoder call will 
		   be 0, AKA nothing will be unread in the packet.
		 */
		int nValsRead = 0;
		int nValsExpect = DasDs_codecItemsAt(pThis, i);

		/* A variable item-count run (numItems="*") splits on who can know the run
		   lengths.  
		    * Knowable up front: "[idx|N]" count tags, or the packet edge, this driver
		      grabs the sections and feeds the codec.  

		    * Only discoverable in-band: (idxTerm) and the codec self-bounds, handing
		      back the unconsumed bytes.

		   Whoever discovers a run boundary calls markEnd for it.

		   The run-tag provides a count of atoms (like numItems); the codec reads them
		   flat and the array's fixed inner indices auto-roll them into vectors etc. 
		   (a run of 3 three-vectors is [j|9]). A string or blob is an atom with an
		   internal index. */
		int iRagged = -1;

		if(nValsExpect < 1){
			bool bLastVar = (i == (nSzEncs - 1));

			/* Terminator-bounded: codec business, any packet position. */
			if(DasCodec_isText(pCodec) && (pCodec->nSep > 1)){
				nUnReadBytes = DasCodec_decodeRuns(pCodec, pRaw, nBufLen, bLastVar, NULL);
				if(nUnReadBytes < 0)
					return -1 * nUnReadBytes;
				if((nErr = DasBuf_consume(pBuf, nBufLen - nUnReadBytes)) != DAS_OKAY)
					return nErr;
				continue;
			}

			int aRagIdx[DASIDX_MAX];
			int nLvls = DasCodec_findRagged(pCodec, aRagIdx);
			if(nLvls < 0)
				return -1 * nLvls;
			int dLast = aRagIdx[nLvls - 1];

			ptrdiff_t aShape[DASIDX_MAX];
			DasAry_shape(pCodec->pAry, aShape);

			/* Tag-bounded: "[idx|N]" runs, nested for multi-level raggedness.  A
			   NON-text run is always tagged, any position: '[' is a legal data byte,
			   so tag-vs-frame at the packet edge would be wire-ambiguous.  The walk
			   depth (dLast), not the ragged count, is the discriminator: a fixed
			   extent above the ragged index (the "*;3;*" sandwich) means multiple
			   runs per record, which one packet frame cannot bound. */
			if(!DasCodec_isText(pCodec) || !bLastVar || (dLast > 1)){
				int nUsed = _decode_ragged_run(pCodec, pRaw, nBufLen, aShape, 1, dLast);
				if(nUsed < 0)
					return -1 * nUsed;
				if((nErr = DasBuf_consume(pBuf, nUsed)) != DAS_OKAY)
					return nErr;
				nUnReadBytes = nBufLen - nUsed;
				continue;
			}

			/* TEXT with no terminators declared, single ragged level, last variable:
			   the packet frame bounds the run (ex19-class; the ABSENT idxTerm is the
			   discriminator binary doesn't have).  Fall through to the straight read;
			   the markEnd below closes the level. */
			iRagged = aRagIdx[0];
		}

		const uint8_t* pDecBuf = pRaw;
		int nDecLen = nBufLen;
		int nCodecExpect = nValsExpect;

		nUnReadBytes = DasCodec_decode(pCodec, pDecBuf, nDecLen, nCodecExpect, &nValsRead);
		if(nUnReadBytes < 0)
			return -1 * nUnReadBytes;

		if(nCodecExpect > 0){
			if(nCodecExpect != nValsRead)
				return daserrf(DASERR_SERIAL,
					"Expected to parse %d values from a packet for array %s in dataset %s "
					"but received %d.", nCodecExpect, DasAry_id(pCodec->pAry), DasDs_name(pThis),
					nValsRead
				);
		}

		/* DasBuf_data() leaves the read point alone, pass over what was used */
		int nReadBytes = nBufLen - nUnReadBytes;
		assert(nReadBytes > -1);
		if((nErr = DasBuf_consume(pBuf, nReadBytes)) != DAS_OKAY)
			return nErr;

		/* A variable item-count run closes one ragged record here so mark the end
		   of the ragged index (iRagged) which might *not* be the last index of the
		   array.  Non-ragged indices are autorolled by the DasAry.  

		   Fixed inner shapes auto-roll once full; ragged ones (uShape 0) are manual.
		*/
		if((nValsExpect < 1) && (iRagged >= 1))
			DasAry_markEnd(pCodec->pAry, iRagged);
	}

	if(nUnReadBytes > 0){
		daslog_warnf("%d unread bytes at the end of the packet for dataset %s", 
			nUnReadBytes, DasDs_name(pThis)
		);
	}

	return DAS_OKAY;
}

/* ************************************************************************* */
/* Encode data for a dataset */

/* Write the variable-count run along array index d -- the write mirror of
   _decode_ragged_run.  Only a RAGGED index writes an "[idx|N]" count tag; a
   fixed extent emits its children bare, exactly its declared count (a partial
   parent, e.g. a stream cut mid-record, is not encodable).

   An OUTER tag counts child runs (DasAry_lengthIn)

   the INNER-MOST counts wire values (DasAry_itemsIn).  This in needed
   for vectors, as well as matrices & quaternions when they are supported

   See DasAry_itemsIn for how this distinguishes strings/blobs from vectors

   Labels follow index position, 'j' for array index 1. aAddr pins our 
   upper level location and can be up to DASIDX_MAX -1 long.

   Returns values written, or -1 * das error. 
*/
static int _encode_ragged_run(
	DasCodec* pCodec, DasBuf* pBuf, ptrdiff_t* aAddr, int d, int dLast,
	const ptrdiff_t* aShape
){
	char sTag[32];
	das_errcode nRet;

	if(d == dLast){
		size_t uVals = DasAry_itemsIn(pCodec->pAry, d, aAddr);
		if(uVals < 1)
			return -1 * daserrf(DASERR_SERIAL,
				"No values under index %d to encode for array %s", d,
				DasAry_id(pCodec->pAry)
			);
		int nTag = snprintf(sTag, sizeof(sTag), "[%c|%zu]", (char)('i' + d), uVals);
		if((nRet = DasBuf_write(pBuf, sTag, nTag)) != DAS_OKAY)
			return -1 * nRet;

		int nVals = DasCodec_encode(pCodec, pBuf, d, aAddr, (int)uVals, 0);
		if(nVals < 0)
			return nVals;
		if((size_t)nVals != uVals)
			return -1 * daserrf(DASERR_SERIAL,
				"Tagged %zu values for array %s but the codec wrote %d",
				uVals, DasAry_id(pCodec->pAry), nVals
			);
		return nVals;
	}

	size_t uKids = DasAry_lengthIn(pCodec->pAry, d, aAddr);
	if(uKids < 1)
		return -1 * daserrf(DASERR_SERIAL,
			"No sub-runs under index %d to encode for array %s", d,
			DasAry_id(pCodec->pAry)
		);
	if(aShape[d] >= 0){
		if(uKids != (size_t)aShape[d])
			return -1 * daserrf(DASERR_SERIAL,
				"Fixed extent at index %d of array %s holds %zu of %td sub-runs",
				d, DasAry_id(pCodec->pAry), uKids, aShape[d]
			);
	}
	else{
		int nTag = snprintf(sTag, sizeof(sTag), "[%c|%zu]", (char)('i' + d), uKids);
		if((nRet = DasBuf_write(pBuf, sTag, nTag)) != DAS_OKAY)
			return -1 * nRet;
	}

	int nVals = 0;
	for(size_t u = 0; u < uKids; ++u){
		aAddr[d] = (ptrdiff_t)u;
		int nSub = _encode_ragged_run(pCodec, pBuf, aAddr, d + 1, dLast, aShape);
		if(nSub < 0)
			return nSub;
		nVals += nSub;
	}
	return nVals;
}

/* Encode one major index's worth of packet data for a dataset
 * 
 * This function can be call repeatedly in a loop, with a negative return
 * value indicating the normal completion of the loop.
 * 
 * @param pThis A pointer to a dataset object
 * 
 * @param pBuf A pointer to a DasBuf object to receive the serialized data
 *        for one increment of the major index of the dataset.
 * 
 * @returns DAS_OKAY to indicate data was serialized for the given index.
 *          A positive error code if there was a problem sending data.
 */

das_errcode DasDs_encodeData(DasDs* pThis, DasBuf* pBuf, ptrdiff_t iIdx0)
{
	
	if(DasDs_numCodecs(pThis) == 0){
		return daserrf(DASERR_SERIAL, 
			"No decoders are defined for dataset %s in group %s", DasDs_name(pThis), DasDs_group(pThis)
		);
	}

	int nSzEncs = (int)DasDs_numCodecs(pThis);
	int nValsExpect = 0;
	int nValsWrote = 0;
	bool bLast = false;
	for(int i = 0; i < nSzEncs; ++i){
		DasCodec* pCodec = DasDs_codecAt(pThis, i);
		
		/* Encoder returns the number of values it wrote */
		nValsWrote = 0;
		nValsExpect = DasDs_codecItemsAt(pThis, i);

		bLast = (i == ((nSzEncs) - 1));

		/* Variable-count UTF8 runs are terminator-bounded and the codec finds
		   the boundaries for us.

		   Binary variable-count runs always need [idx|N] index-run tags, any position 
		   because the wire has no way to distinguish a tag from data, so we can't
		   be flexible here. (see the matching rule in DasDs_decodeData). 
		*/
		bool bRaggedText = (nValsExpect < 1) && DasCodec_isText(pCodec) && (pCodec->nSep > 1);
		bool bRaggedTags = false;
		int dLast = 0;
		ptrdiff_t aShape[DASIDX_MAX];
		if((nValsExpect < 1) && !bRaggedText){
			int aRagIdx[DASIDX_MAX];
			int nLvls = DasCodec_findRagged(pCodec, aRagIdx);
			if(nLvls < 0)
				return -1 * nLvls;
			dLast = aRagIdx[nLvls - 1];
			DasAry_shape(pCodec->pAry, aShape);
			/* Walk depth, not ragged count: a fixed extent above the ragged index
			   means multiple runs per record, un-boundable by one packet frame. */
			bRaggedTags = !DasCodec_isText(pCodec) || !bLast || (dLast > 1);
		}

		if(bRaggedText){
			nValsWrote = DasCodec_encodeRuns(pCodec, pBuf, iIdx0);
		}
		else if(bRaggedTags){
			ptrdiff_t aAddr[DASIDX_MAX] = {0};
			aAddr[0] = iIdx0;
			nValsWrote = _encode_ragged_run(pCodec, pBuf, aAddr, 1, dLast, aShape);
		}
		else{
			nValsWrote = DasCodec_encode(
				pCodec, pBuf, DAS_ADDR1(iIdx0), nValsExpect, bLast ? DASENC_PKT_LAST : 0
			);
		}
		if(nValsWrote < 0){
			return -1*nValsWrote;  /* negative indicates error condition */
		}
		
		if(nValsExpect > 0){
			if(nValsExpect != nValsWrote)
				return daserrf(DASERR_SERIAL, 
					"Expected to write %d values to a packet for array %s in dataset %s "
					"but wrote %d instead.", nValsExpect, DasAry_id(pCodec->pAry), 
					DasDs_name(pThis), nValsWrote
				);
		}
		else{
			/* Even for variable number of items, we expect to write something */
			if(nValsWrote == 0){
				return daserrf(DASERR_SERIAL, "No values written for array %s in dataset %s",
					DasAry_id(pCodec->pAry), DasDs_name(pThis)
				);
			}
		}

	}

	return DAS_OKAY;
}