/* Copyright (C) 2026  Chris Piker <chris-piker@uiowa.edu>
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

/* *************************************************************************

   das3_bin_avgsec: Reduce das3 streams by averaging over time

**************************************************************************** */

#define _POSIX_C_SOURCE 200112L

#include <math.h>
#include <float.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <das3/core.h>

#define PROG "das3_bin_avgsec"
#define PERR (DASERR_MAX + 1)

/* ************************************************************************* */
void prnHelp(void)
{
	printf(
"SYNOPSIS\n"
"   das3_bin_avgsec - Reduce a das3 stream by averaging over time\n"
"\n"
"USAGE\n"
"   READER | das3_bin_avgsec [options] BIN_SECONDS\n"
"\n"
"DESCRIPTION\n"
"   das3_bin_avgsec reads a das3 stream on standard input, averages the data\n"
"   into time bins BIN_SECONDS wide, and writes a smaller das3 stream to\n"
"   standard output.  Use it to make low resolution versions of large\n"
"   datasets, for plotting long time spans or for filling a data cache.\n"
"\n"
"   Each dataset in the stream is averaged on its own.  For each bin the\n"
"   output has one record: its time is the middle of the bin and its values\n"
"   are the averages of all the input records whose times fall inside the\n"
"   bin.  Spectra are averaged frequency by frequency, vectors component by\n"
"   component.  Fill values, and values outside a dataset's validMin to\n"
"   validMax range, are left out of the averages.  A bin with no valid input\n"
"   values gets a fill value, and an empty bin produces no output at all.\n"
"\n"
"   Bins start at 00:00:00 UTC on the day of the first record, unless -b is\n"
"   given.  Bin widths that divide evenly into a day (1, 60, 0.25 seconds,\n"
"   and so on) give the same bin times whichever day a run starts on, so the\n"
"   output of separate runs, such as daily cache files, lines up.\n"
"\n"
"   Waveforms are handled the same way as by das2_bin_avgsec.  If one input\n"
"   record spans less time than a bin, each output bin holds a single value\n"
"   averaged over every sample from every waveform in the bin.  Use -r and -s\n"
"   to keep the signal's envelope and variation.  If a waveform is longer\n"
"   than a bin, waveforms are averaged sample by sample instead.\n"
"\n"
"   Datasets without a time axis are passed through unchanged.  Comments in\n"
"   the input are passed through, progress messages are dropped.\n"
"\n"
"   This program averages numbers only.  A dataset with text or other\n"
"   values that aren't numbers, such as embedded images, is an error; leave\n"
"   those out of the reader's output.  It also reads das3 streams only and\n"
"   stops with an error on a das2 stream, use das2_bin_avgsec for those.\n"
"\n"
"ARGUMENTS\n"
"   BIN_SECONDS\n"
"             The width of each time bin in seconds, for example 60 for one\n"
"             minute averages or 0.5 for half second averages.\n"
"\n"
"OPTIONS\n"
"   -b BEGIN  Start the first bin at the time BEGIN instead of at the start\n"
"             of the day, for example -b 2017-01-01T00:00:30.\n"
"\n"
"   -w SECS, --window=SECS\n"
"             Keep each bin open for SECS seconds of data past its end before\n"
"             writing it, so records that arrive a little out of time order\n"
"             still land in the right bin.  The default, 0, writes a bin as\n"
"             soon as a later record arrives.  A record that arrives after\n"
"             its bin was written is an error.\n"
"\n"
"   -r        Also output the minimum and maximum value in each bin.\n"
"\n"
"   -s        Also output the standard deviation of the values in each bin.\n"
"\n"
"   -c, --count\n"
"             Also output the number of values averaged into each bin.\n"
"\n"
"   -p        Accepted for compatibility with das2_bin_avgsec and ignored,\n"
"             progress messages are always dropped.\n"
"\n"
"   -l LEVEL, --log=LEVEL\n"
"             How much to print to standard error, one of: critical, error,\n"
"             warning, info, debug.  The default is warning.\n"
"\n"
"   -h, --help\n"
"             Show this help text and exit.\n"
"\n"
"EXIT STATUS\n"
"   0 on success, including a stream that ends with a \"no data in interval\"\n"
"   message.  Nonzero for a bad command line, a das2 input stream, values\n"
"   that aren't numbers, records too far out of time order for the -w\n"
"   window, or input that can't be read.\n"
"\n"
"EXAMPLES\n"
"   Reduce a day of data to one minute averages and print it as text:\n"
"\n"
"      READER 2017-01-01 2017-01-02 | das3_bin_avgsec 60 | das3_text\n"
"\n"
"   Reduce waveforms to one second bins, keeping the min, max and spread:\n"
"\n"
"      READER 2017-01-01 2017-01-02 | das3_bin_avgsec -r -s 1 > out.d3b\n"
"\n"
"MAINTAINER\n"
"   Chris Piker <chris-piker@uiowa.edu>\n"
"\n"
"SEE ALSO\n"
"   das2_bin_avgsec   Reduce a das2 stream by averaging over time\n"
"   das3_text         Print a das stream as text\n"
"   das3_csv          Convert a das stream to CSV\n"
"   https://das2.org\n"
"\n");
}

/* ************************************************************************* */
/* Accumulators.  One per output array.  Each holds a ring of bins, enough
   for every bin the -w window can keep open, and each bin has a set of
   running statistics per output item.  Values are kept as doubles; times as
   us2000, so every time encoding bins alike. */

enum acc_op { OP_MEAN, OP_MIN, OP_MAX, OP_SUM, OP_BINTIME };

typedef struct acc {
	DasAry* pIn;
	DasAry* pOut;
	DasAry* pMin;       /* optional statistics, NULL if not wanted */
	DasAry* pMax;
	DasAry* pStd;
	DasAry* pCnt;
	int nOp;            /* how the bin's value is made from its inputs */
	bool bCollapse;     /* all input items feed output item 0 (waveforms) */
	size_t uInItems;    /* values per input record */
	size_t uOutItems;   /* values per output record */
	double rLo;         /* valid range, input units */
	double rHi;
	double* aStats;     /* per slot: n, mean, M2, min, max, uOutItems each */
	double* aVal;       /* scratch, one output record */
	uint8_t* pRec;
} Acc;

typedef struct ds_state {
	DasDs* pDsOut;
	int nPktId;
	bool bActive;       /* false after its ID is taken by another dataset */
	bool bPass;         /* no time axis, packets go through untouched */
	DasAry* pTime;      /* input array with each record's time */
	Acc* aAcc;
	size_t uAcc;
	size_t uSlots;      /* bins the window can hold open at once */
	int64_t* aSlotBin;  /* bin held by each slot, or BIN_NONE */
	bool bOpen;         /* some bin holds data */
	int64_t nLo;        /* lowest and highest open bins */
	int64_t nHi;
	bool bClosed;       /* nClosed is set */
	int64_t nClosed;    /* the highest bin already written */
	double rNewest;     /* latest record time seen, us2000 */
	struct ds_state* pNext;
} DsState;

typedef struct context {
	double rBinSec;
	double rBinUs;
	bool bAnchor;
	double rAnchor;     /* us2000 start of bin 0 */
	double rWindowSec;  /* how long a bin waits for late records */
	double rWindowUs;
	bool bRange;
	bool bStdDev;
	bool bCount;
	DasIO* pOut;
	DasStream* pSdOut;
	DsState* pStates;
} Context;

/* ************************************************************************* */
/* Values in any storage type to and from double */

static bool _isTimeAry(const DasAry* pAry)
{
	return (DasAry_vt(pAry) == DASVT_TIME) || DasUnits_isTimePoint(DasAry_units(pAry));
}

static double _readVal(const DasAry* pAry, const uint8_t* pVal)
{
	das_vt vt = DasAry_vt(pAry);
	if(vt == DASVT_TIME)
		return DasTime_toPoint((const DasTime*)pVal, DASUNITS_US2000);

	double rVal = NAN;
	daset_toDouble((das_et)vt, pVal, &rVal);
	if(DasUnits_isTimePoint(DasAry_units(pAry)))
		rVal = DasUnits_convert(rVal, DasAry_units(pAry), DASUNITS_US2000);
	return rVal;
}

static void _writeVal(const DasAry* pAry, double rVal, uint8_t* pDest)
{
	das_vt vt = DasAry_vt(pAry);
	if(vt == DASVT_TIME){
		DasTime_fromPoint((DasTime*)pDest, rVal, DASUNITS_US2000);
		return;
	}
	if(DasUnits_isTimePoint(DasAry_units(pAry)))
		rVal = DasUnits_convert(rVal, DASUNITS_US2000, DasAry_units(pAry));
	dasval_convert(DASVT_DOUBLE, (const uint8_t*)&rVal, NULL, vt, pDest, NULL, DASVAL_NOERR_RNG);
}

/* validMin/validMax from a dimension, in the given units */
static void _validRange(const DasDim* pDim, DasUnits units, double* pLo, double* pHi)
{
	const char* aProp[2] = {"validMin", "validMax"};
	double* aOut[2] = {pLo, pHi};
	*pLo = -DBL_MAX;
	*pHi =  DBL_MAX;
	for(int i = 0; i < 2; ++i){
		const DasProp* pProp = DasDesc_prop((const DasDesc*)pDim, aProp[i]);
		double rVal;
		if((pProp == NULL)||(DasProp_toDoubles(pProp, &rVal, 1) != 1)) continue;
		DasUnits have = DasProp_units(pProp);
		if((have != NULL)&&(have != DASUNITS_DIMENSIONLESS)&&(have != units)){
			if(!DasUnits_canConvert(have, units)){
				daslog_warnf("Ignoring %s of %s, '%s' does not convert to '%s'",
					aProp[i], DasDim_name(pDim), have, units
				);
				continue;
			}
			rVal = DasUnits_convert(rVal, have, units);
		}
		*(aOut[i]) = rVal;
	}
}

/* ************************************************************************* */
/* Accumulator life cycle */

#define BIN_NONE INT64_MIN

/* One bin's running statistics inside an accumulator's ring */
typedef struct bin_stats {
	double* aN;
	double* aMean;
	double* aM2;
	double* aMin;
	double* aMax;
} BinStats;

static BinStats _slot(const Acc* pAcc, size_t uSlot)
{
	size_t n = pAcc->uOutItems;
	double* p = pAcc->aStats + uSlot*5*n;
	BinStats bs = {p, p + n, p + 2*n, p + 3*n, p + 4*n};
	return bs;
}

static das_errcode _initAcc(Acc* pAcc, size_t uInItems, size_t uOutItems, size_t uSlots)
{
	pAcc->uInItems = uInItems;
	pAcc->uOutItems = uOutItems;
	pAcc->rLo = -DBL_MAX;
	pAcc->rHi =  DBL_MAX;

	pAcc->aStats = (double*)calloc(5*uSlots*uOutItems, sizeof(double));
	pAcc->aVal = (double*)calloc(uOutItems, sizeof(double));
	pAcc->pRec = (uint8_t*)calloc(uOutItems, sizeof(DasTime) > 8 ? sizeof(DasTime) : 8);
	if((pAcc->aStats == NULL)||(pAcc->aVal == NULL)||(pAcc->pRec == NULL))
		return daserrf(PERR, "Out of memory for %zu values in %zu bins", uOutItems, uSlots);
	return DAS_OKAY;
}

static das_errcode _accRec(Acc* pAcc, ptrdiff_t iRec, size_t uSlot)
{
	ptrdiff_t nVals = 0;
	const uint8_t* pVals = DasAry_valsIn(pAcc->pIn, DasAry_vt(pAcc->pIn), 1, &iRec, &nVals);
	if(pVals == NULL) return (nVals < 0) ? -nVals : PERR;
	if((size_t)nVals != pAcc->uInItems)
		return daserrf(PERR, "Array %s has %td values in record %td, expected %zu. "
			"Records that change length are not supported.",
			DasAry_id(pAcc->pIn), nVals, iRec, pAcc->uInItems
		);

	size_t uSz = DasAry_valSize(pAcc->pIn);
	const uint8_t* pFill = DasAry_fill(pAcc->pIn);
	BinStats bs = _slot(pAcc, uSlot);

	for(size_t u = 0; u < pAcc->uInItems; ++u){
		const uint8_t* pVal = pVals + u*uSz;
		if((pFill != NULL) && (memcmp(pVal, pFill, uSz) == 0)) continue;

		double rVal = _readVal(pAcc->pIn, pVal);
		if(!isfinite(rVal) || (rVal < pAcc->rLo) || (rVal > pAcc->rHi)) continue;

		size_t o = pAcc->bCollapse ? 0 : u;
		double rN = (bs.aN[o] += 1.0);
		double rDelta = rVal - bs.aMean[o];
		bs.aMean[o] += rDelta / rN;
		bs.aM2[o] += rDelta * (rVal - bs.aMean[o]);
		if((rN == 1.0)||(rVal < bs.aMin[o])) bs.aMin[o] = rVal;
		if((rN == 1.0)||(rVal > bs.aMax[o])) bs.aMax[o] = rVal;
	}
	return DAS_OKAY;
}

/* Append one record of aVal to an output array, fill where aN is 0 */
static das_errcode _appendRec(Acc* pAcc, DasAry* pAry, const double* aN)
{
	size_t uSz = DasAry_valSize(pAry);
	const uint8_t* pFill = DasAry_fill(pAry);
	for(size_t u = 0; u < pAcc->uOutItems; ++u){
		uint8_t* pDest = pAcc->pRec + u*uSz;
		if((aN != NULL) && (aN[u] == 0.0))
			memcpy(pDest, pFill, uSz);
		else
			_writeVal(pAry, pAcc->aVal[u], pDest);
	}
	if(DasAry_append(pAry, pAcc->pRec, pAcc->uOutItems) == NULL)
		return daserrf(PERR, "Couldn't append to array %s", DasAry_id(pAry));
	return DAS_OKAY;
}

static das_errcode _emitAcc(Acc* pAcc, size_t uSlot, double rBinCenter)
{
	das_errcode nRet;
	size_t uN = pAcc->uOutItems;
	BinStats bs = _slot(pAcc, uSlot);

	for(size_t u = 0; u < uN; ++u){
		switch(pAcc->nOp){
		case OP_BINTIME: pAcc->aVal[u] = rBinCenter;              break;
		case OP_MIN:     pAcc->aVal[u] = bs.aMin[u];              break;
		case OP_MAX:     pAcc->aVal[u] = bs.aMax[u];              break;
		case OP_SUM:     pAcc->aVal[u] = bs.aMean[u]*bs.aN[u];    break;
		default:         pAcc->aVal[u] = bs.aMean[u];             break;
		}
	}
	if((nRet = _appendRec(pAcc, pAcc->pOut, (pAcc->nOp == OP_BINTIME) ? NULL : bs.aN)) != 0)
		return nRet;

	if(pAcc->pMin){
		memcpy(pAcc->aVal, bs.aMin, uN*sizeof(double));
		if((nRet = _appendRec(pAcc, pAcc->pMin, bs.aN)) != 0) return nRet;
	}
	if(pAcc->pMax){
		memcpy(pAcc->aVal, bs.aMax, uN*sizeof(double));
		if((nRet = _appendRec(pAcc, pAcc->pMax, bs.aN)) != 0) return nRet;
	}
	if(pAcc->pStd){
		/* Sample standard deviation, as das2_bin_avgsec; one value gives 0 */
		for(size_t u = 0; u < uN; ++u)
			pAcc->aVal[u] = (bs.aN[u] > 1.0) ? sqrt(bs.aM2[u]/(bs.aN[u] - 1.0)) : 0.0;
		if((nRet = _appendRec(pAcc, pAcc->pStd, bs.aN)) != 0) return nRet;
	}
	if(pAcc->pCnt){
		memcpy(pAcc->aVal, bs.aN, uN*sizeof(double));
		if((nRet = _appendRec(pAcc, pAcc->pCnt, NULL)) != 0) return nRet;
	}

	memset(bs.aN, 0, 5*uN*sizeof(double));
	return DAS_OKAY;
}

static size_t _slotOf(const DsState* pSt, int64_t nBin)
{
	int64_t n = (int64_t)pSt->uSlots;
	return (size_t)(((nBin % n) + n) % n);
}

/* Write out the open bins, oldest first.  Unless bAll, only those whose end
   is more than the window behind the newest record. */
static das_errcode _closeBins(Context* pCtx, DsState* pSt, bool bAll)
{
	das_errcode nRet;
	while(pSt->bOpen && (pSt->nLo <= pSt->nHi)){
		double rEnd = pCtx->rAnchor + (double)(pSt->nLo + 1)*pCtx->rBinUs;
		if(!bAll && (rEnd + pCtx->rWindowUs > pSt->rNewest)) break;

		size_t uSlot = _slotOf(pSt, pSt->nLo);
		if(pSt->aSlotBin[uSlot] == pSt->nLo){
			double rCenter = rEnd - 0.5*pCtx->rBinUs;
			for(size_t u = 0; u < pSt->uAcc; ++u)
				if((nRet = _emitAcc(pSt->aAcc + u, uSlot, rCenter)) != DAS_OKAY) return nRet;

			nRet = DasIO_writeData(pCtx->pOut, (DasDesc*)pSt->pDsOut, pSt->nPktId);
			DasDs_clearIdx0(pSt->pDsOut);
			if(nRet != DAS_OKAY) return nRet;
			pSt->aSlotBin[uSlot] = BIN_NONE;
		}
		pSt->bClosed = true;
		pSt->nClosed = pSt->nLo;
		pSt->nLo += 1;
	}
	if(pSt->nLo > pSt->nHi) pSt->bOpen = false;
	return DAS_OKAY;
}

/* ************************************************************************* */
/* Building the output dataset */

/* True if the array's values arrive in data packets, not the header */
static bool _hasCodec(const DasDs* pDs, const DasAry* pAry)
{
	DasCodec* pCodec;
	int nItems;
	return DasDs_codecFor(pDs, DasAry_id(pAry), &pCodec, &nItems) == 1;
}

/* The array each record's time comes from: the reference time if the time
   axis has one (waveforms), else its center. */
static DasVar* _timeVar(DasDs* pDs, DasDim** ppDim)
{
	const char* aRoles[2] = {DASDIM_ROLE_REF, DASDIM_ROLE_CENTER};
	size_t uDims = DasDs_numDims(pDs, DASDIMTYPE_COORD);
	for(size_t uD = 0; uD < uDims; ++uD){
		DasDim* pDim = DasDs_dimAt(pDs, uD, DASDIMTYPE_COORD);
		for(int i = 0; i < 2; ++i){
			DasVar* pVar = DasDim_var(pDim, aRoles[i]);
			if((pVar == NULL) || !DasVar_hasAry(pVar)) continue;
			if(!DasUnits_isTimePoint(DasVar_units(pVar))) continue;
			if(!_hasCodec(pDs, DasVar_ary(pVar))) continue;
			*ppDim = pDim;
			return pVar;
		}
	}
	return NULL;
}

/* A waveform collapses to one value per bin, as in das2_bin_avgsec, when the
   dataset is rank 2, index 1 is the time offset, the offsets span no more
   than a bin, and everything else along index 1 is scalar data. */
static bool _canCollapse(Context* pCtx, DasDs* pDs, DasDim* pTimeDim)
{
	DasVar* pOff = DasDim_var(pTimeDim, DASDIM_ROLE_OFFSET);
	if((DasDs_rank(pDs) != 2) || (pOff == NULL)) return false;

	ptrdiff_t aShape[DASIDX_MAX];
	DasDs_shape(pDs, aShape);
	DasUnits units = DasVar_units(pOff);
	if((aShape[1] < 1) || !DasUnits_canConvert(units, DASUNITS_SECONDS)) return false;

	double rLo = DBL_MAX, rHi = -DBL_MAX;
	uint8_t aWork[64];
	DasByteSeq work = {aWork, sizeof(aWork)};
	for(ptrdiff_t i = 0; i < aShape[1]; ++i){
		ptrdiff_t aAddr[2] = {0, i};
		DasDatum dm;
		double rVal;
		if(DasVar_datumAt(pOff, aAddr, work, &dm) < 0) return false;
		if(!DasDatum_toDouble(&dm, &rVal)) return false;
		if(rVal < rLo) rLo = rVal;
		if(rVal > rHi) rHi = rVal;
	}
	if(DasUnits_convert(rHi - rLo, units, DASUNITS_SECONDS) > pCtx->rBinSec)
		return false;

	for(int iType = DASDIMTYPE_COORD; iType <= DASDIMTYPE_DATA; ++iType){
		for(size_t uD = 0; uD < DasDs_numDims(pDs, iType); ++uD){
			DasDim* pDim = DasDs_dimAt(pDs, uD, iType);
			for(size_t uV = 0; uV < DasDim_numVars(pDim); ++uV){
				DasVar* pVar = DasDim_varAt(pDim, uV);
				if(pVar == pOff) continue;
				int8_t aMap[DASIDX_MAX];
				ptrdiff_t aIntr[DASIDX_MAX];
				if(DasVar_idxMap(pVar, aMap) < 0) return false;
				if(DasVar_intrShape(pVar, aIntr) > 0) return false;
				if(aMap[1] == DASIDX_UNUSED) continue;
				if(iType != DASDIMTYPE_DATA) return false;
				if(!_hasCodec(pDs, DasVar_ary(pVar))) return false;
			}
		}
	}
	return true;
}

/* Only numbers can be averaged.  Asks the value class rather than
   DasVar_isNumeric(), which turns down ubyte integers. */
static das_errcode _numericOnly(DasDs* pDs)
{
	for(int iType = DASDIMTYPE_COORD; iType <= DASDIMTYPE_DATA; ++iType){
		for(size_t uD = 0; uD < DasDs_numDims(pDs, iType); ++uD){
			DasDim* pDim = DasDs_dimAt(pDs, uD, iType);
			for(size_t uV = 0; uV < DasDim_numVars(pDim); ++uV){
				das_vt vt = DasVar_vt(DasDim_varAt(pDim, uV));
				if((vt == DASVT_TEXT)||(vt == DASVT_BYTESEQ))
					return daserrf(PERR, "Dataset %s: %s (%s) is text or binary and "
						"can't be averaged, leave it out of the reader's output",
						DasDs_name(pDs), DasDim_name(pDim), DasDim_roleAt(pDim, uV)
					);
			}
		}
	}
	return DAS_OKAY;
}

typedef struct ary_map {
	DasAry* pIn;
	DasAry* pOut;
	bool bVals;        /* has a codec, so values arrive in each record */
	bool bCollapse;
	Acc* pAcc;
} AryMap;

static AryMap* _findMap(AryMap* aMap, size_t uMaps, const DasAry* pIn)
{
	for(size_t u = 0; u < uMaps; ++u) if(aMap[u].pIn == pIn) return aMap + u;
	return NULL;
}

/* A new array to receive bin values, same layout as the input record */
static DasAry* _newOutAry(const DasAry* pIn, const char* sId, das_vt vt, bool bCollapse)
{
	ptrdiff_t aShape[DASIDX_MAX];
	size_t aSz[DASIDX_MAX];
	int nRank = DasAry_shape(pIn, aShape);
	if(bCollapse) nRank = 1;
	for(int i = 0; i < nRank; ++i) aSz[i] = (aShape[i] < 0) ? 0 : (size_t)aShape[i];
	aSz[0] = 0;

	const uint8_t* pFill = DasAry_fill(pIn);
	uint8_t aFill[sizeof(double)];
	if((vt != DasAry_vt(pIn)) && (pFill != NULL)){
		dasval_convert(DasAry_vt(pIn), pFill, NULL, vt, aFill, NULL, DASVAL_NOERR_RNG);
		pFill = aFill;
	}
	DasUnits units = (vt == DASVT_UINT) ? DASUNITS_DIMENSIONLESS : DasAry_units(pIn);
	if(vt == DASVT_UINT) pFill = NULL;
	return new_DasAry(sId, vt, 0, pFill, nRank, aSz, units);
}

/* Averages of integers aren't integers.  A float holds every 8 and 16 bit
   value exactly, wider integers need a double to keep their low digits. */
static das_vt _outVt(const DasAry* pIn)
{
	das_vt vt = DasAry_vt(pIn);
	if((vt == DASVT_FLOAT)||(vt == DASVT_DOUBLE)||_isTimeAry(pIn)) return vt;
	if(dasvt_size(vt) <= 2) return DASVT_FLOAT;
	return DASVT_DOUBLE;
}

/* A variable for the output dataset reading pAry where pVar read its input */
static DasVar* _outVar(const DasVar* pVar, DasAry* pAry, bool bRank1)
{
	if(!bRank1){
		DasVar* pNew = new_DasVar_copy(pVar);
		if((pNew != NULL) && (pAry != NULL) && (pAry != DasVar_ary(pVar))){
			if(!DasVar_setAry(pNew, pAry)){ dec_DasVar(pNew); return NULL; }
		}
		return pNew;
	}

	/* Collapsed waveform dataset, only index 0 survives */
	int8_t aMap[DASIDX_MAX];
	DasVar_idxMap(pVar, aMap);
	int8_t aNew[DASIDX_MAX];
	for(int i = 0; i < DASIDX_MAX; ++i) aNew[i] = DASIDX_UNUSED;
	aNew[0] = aMap[0];
	DasAry* pUse = (pAry != NULL) ? pAry : DasVar_ary(pVar);
	return new_DasVarAry(pUse, 1, aNew, DasAry_units(pUse), DasVar_form(pVar));
}

static das_errcode _addStat(
	DasDs* pDsOut, DasDim* pDimOut, const DasVar* pSrcVar, AryMap* pMap,
	const char* sRole, const char* sSuffix, DasAry** ppStat, bool bRank1
){
	if(DasDim_var(pDimOut, sRole) != NULL){
		daslog_infof("%s already has a %s, not adding another", DasDim_name(pDimOut), sRole);
		return DAS_OKAY;
	}
	char sId[DASID_SZ];
	snprintf(sId, DASID_SZ, "%s_%s", DasAry_id(pMap->pOut), sSuffix);
	das_vt vt = (strcmp(sRole, DASDIM_ROLE_COUNT) == 0) ? DASVT_UINT : DasAry_vt(pMap->pOut);

	DasAry* pAry = _newOutAry(pMap->pIn, sId, vt, pMap->bCollapse);
	if(pAry == NULL) return PERR;
	if(DasDs_addAry(pDsOut, pAry) != DAS_OKAY){ dec_DasAry(pAry); return PERR; }
	dec_DasAry(pAry);

	DasVar* pVar = _outVar(pSrcVar, pAry, bRank1);
	if(pVar == NULL) return PERR;
	if(!DasDim_addVar(pDimOut, sRole, pVar)){ dec_DasVar(pVar); return PERR; }
	*ppStat = pAry;
	return DAS_OKAY;
}

/* Text reals are written "% 10.3e", so a fixed width text field needs room
   for that plus its separator, whatever width the input values used. */
#define TEXT_NUM_MIN 11

/* The write codec for one output array.  The output keeps the input's
   encoding: binary stays binary, text stays text, fixed width stays fixed and
   variable stays variable.  Where averaging turned integers into reals the
   values become reals in the same kind of encoding.  Counts are 4-byte
   integers, or integer text in a text field. */
static das_errcode _makeCodec(
	DasDs* pDsIn, DasDs* pDsOut, DasAry* pAry, const AryMap* aMap, size_t uMaps,
	const DsState* pSt
){
	const DasAry* pSrc = NULL;
	size_t uItems = 0;
	bool bCount = false;
	for(size_t u = 0; u < uMaps; ++u){
		if(aMap[u].bVals && (aMap[u].pOut == pAry)){
			pSrc = aMap[u].pIn;
			uItems = aMap[u].pAcc->uOutItems;
		}
	}
	for(size_t u = 0; (pSrc == NULL) && (u < pSt->uAcc); ++u){
		const Acc* pA = pSt->aAcc + u;
		if((pAry == pA->pMin)||(pAry == pA->pMax)||(pAry == pA->pStd)||(pAry == pA->pCnt)){
			pSrc = pA->pIn;
			uItems = pA->uOutItems;
			bCount = (pAry == pA->pCnt);
		}
	}
	if(pSrc == NULL) return DAS_OKAY;   /* header values */

	DasCodec* pIn = NULL;
	int nItems = 0;
	DasDs_codecFor(pDsIn, DasAry_id(pSrc), &pIn, &nItems);
	size_t uNew = DasDs_numCodecs(pDsOut);
	bool bSameVt = !bCount && (DasAry_vt(pAry) == DasAry_vt(pSrc));
	const char* sSem = bCount ? DASSEM_INT : DASSEM_REAL;
	DasCodec* pNew = NULL;

	if(!DasCodec_isText(pIn)){
		if(bSameVt)
			pNew = DasDs_cloneCodec(pDsOut, DasAry_id(pAry), pIn, (int)uItems, DASCODEC_WRITE);
		else
			pNew = DasDs_makeFixedCodec(pDsOut, DasAry_id(pAry), sSem,
				bCount ? DASENC_LEUINT : DASENC_LEREAL, (int)dasvt_size(DasAry_vt(pAry)),
				(int)uItems, DASCODEC_WRITE);
		return (pNew == NULL) ? PERR : DAS_OKAY;
	}

	int nWidth = DasCodec_itemBytes(pIn);
	if(bSameVt)
		pNew = DasDs_cloneCodec(pDsOut, DasAry_id(pAry), pIn, (int)uItems, DASCODEC_WRITE);
	else
		pNew = DasDs_makeFixedCodec(pDsOut, DasAry_id(pAry), sSem, DASENC_UTF8,
			TEXT_NUM_MIN, (int)uItems, DASCODEC_WRITE);
	if(pNew == NULL) return PERR;

	/* Bin centers print at the input's own time width */
	if(_isTimeAry(pAry)) return DAS_OKAY;

	if(nWidth <= 0)
		return DasDs_updateCodec(pDsOut, uNew, DASCODEC_WRITE, NULL, NULL,
			DASCODEC_ITEM_TERM, ' ', NULL, NULL);

	int nOut = (nWidth > TEXT_NUM_MIN) ? nWidth : TEXT_NUM_MIN;
	if(DasCodec_itemBytes(pNew) == nOut) return DAS_OKAY;
	return DasDs_updateCodec(pDsOut, uNew, DASCODEC_WRITE, NULL, NULL,
		(int16_t)nOut, 0, NULL, NULL);
}

static void _setResProps(Context* pCtx, DasDim* pDimOut)
{
	DasDesc* pDesc = (DasDesc*)pDimOut;
	double rRes = pCtx->rBinSec;
	double rWidth = 0.0;
	if((DasDesc_valDatum(pDesc, "tagWidth", DASUNITS_SECONDS, &rWidth) > 0) && (rWidth >= rRes))
		rRes = rWidth;
	else
		DasDesc_setValDatum(pDesc, "tagWidth", pCtx->rBinSec, DASUNITS_SECONDS);

	DasDesc_setValDatum(pDesc, "cacheResolution", rRes, DASUNITS_SECONDS);

	char sInfo[64];
	if(rRes < 1.0)          snprintf(sInfo, 64, "(%.0f ms Averages)", rRes*1000);
	else if(rRes < 60.0)    snprintf(sInfo, 64, "(%.1f s Averages)", rRes);
	else if(rRes < 3600.0)  snprintf(sInfo, 64, "(%.1f minute Averages)", rRes/60.0);
	else if(rRes < 86400.0) snprintf(sInfo, 64, "(%.1f hour Averages)", rRes/3600.0);
	else                    snprintf(sInfo, 64, "(%.3g day Averages)", rRes/86400.0);
	DasDesc_setVal(pDesc, "cacheResInfo", sInfo);
}

/* How an input variable's values combine in a bin, by its role */
static int _opForRole(const char* sRole)
{
	if(strcmp(sRole, DASDIM_ROLE_MIN) == 0)   return OP_MIN;
	if(strcmp(sRole, DASDIM_ROLE_MAX) == 0)   return OP_MAX;
	if(strcmp(sRole, DASDIM_ROLE_COUNT) == 0) return OP_SUM;
	return OP_MEAN;
}

static das_errcode _buildOut(Context* pCtx, DasDs* pDsIn, DsState* pSt)
{
	das_errcode nRet = _numericOnly(pDsIn);
	if(nRet != DAS_OKAY) return nRet;

	DasDim* pTimeDim = NULL;
	DasVar* pTimeVar = _timeVar(pDsIn, &pTimeDim);
	if(pTimeVar == NULL){
		daslog_warnf("Dataset %s has no time axis, passing it through unchanged",
			DasDs_name(pDsIn));
		pSt->bPass = true;
		return DAS_OKAY;
	}
	pSt->pTime = DasVar_ary(pTimeVar);

	/* Open bins span less than window/width + 2 bins, see _closeBins */
	pSt->uSlots = (size_t)floor(pCtx->rWindowSec / pCtx->rBinSec) + 2;
	pSt->aSlotBin = (int64_t*)malloc(pSt->uSlots * sizeof(int64_t));
	if(pSt->aSlotBin == NULL) return daserr(PERR, "Out of memory");
	for(size_t u = 0; u < pSt->uSlots; ++u) pSt->aSlotBin[u] = BIN_NONE;

	bool bCollapse = _canCollapse(pCtx, pDsIn, pTimeDim);
	if(bCollapse)
		daslog_infof("Dataset %s: each waveform fits in a bin, collapsing to one "
			"value per bin", DasDs_name(pDsIn));

	DasDs* pDsOut = new_DasDs(DasDs_name(pDsIn), DasDs_group(pDsIn),
		bCollapse ? 1 : DasDs_rank(pDsIn));
	if(pDsOut == NULL) return PERR;
	DasDesc_copyIn((DasDesc*)pDsOut, (DasDesc*)pDsIn);
	if(DasDs_plot(pDsIn) != NULL) DasDs_setPlot(pDsOut, DasDs_plot(pDsIn));

	/* Arrays: header arrays are shared, record arrays get bin arrays */
	size_t uArys = DasDs_numArys(pDsIn);
	AryMap* aMap = (AryMap*)calloc(uArys, sizeof(AryMap));
	pSt->aAcc = (Acc*)calloc(uArys, sizeof(Acc));
	if((aMap == NULL)||(pSt->aAcc == NULL)){ nRet = daserr(PERR, "Out of memory"); goto FAIL; }

	DasVar* pOffVar = bCollapse ? DasDim_var(pTimeDim, DASDIM_ROLE_OFFSET) : NULL;
	DasAry* pOffAry = pOffVar ? DasVar_ary(pOffVar) : NULL;

	for(size_t u = 0; u < uArys; ++u){
		AryMap* pM = aMap + u;
		pM->pIn = DasDs_aryAt(pDsIn, u);
		if(pM->pIn == pOffAry) continue;     /* only the offsets go away */

		DasCodec* pCodec = NULL;
		int nItems = 0;
		pM->bVals = (DasDs_codecFor(pDsIn, DasAry_id(pM->pIn), &pCodec, &nItems) == 1);

		if(!pM->bVals){
			if((nRet = DasDs_addAry(pDsOut, pM->pIn)) != DAS_OKAY) goto FAIL;
			pM->pOut = pM->pIn;
			continue;
		}

		if(DasCodec_numRagged(pCodec) > 0){
			nRet = daserrf(PERR, "Array %s: records that change length are not "
				"supported", DasAry_id(pM->pIn));
			goto FAIL;
		}

		/* Index 1 of a collapsed waveform is the offset, so data arrays two
		   deep become one value per record */
		ptrdiff_t aShape[DASIDX_MAX];
		pM->bCollapse = bCollapse && (DasAry_shape(pM->pIn, aShape) > 1);

		pM->pOut = _newOutAry(pM->pIn, DasAry_id(pM->pIn), _outVt(pM->pIn), pM->bCollapse);
		if(pM->pOut == NULL){ nRet = PERR; goto FAIL; }
		nRet = DasDs_addAry(pDsOut, pM->pOut);
		dec_DasAry(pM->pOut);
		if(nRet != DAS_OKAY) goto FAIL;

		Acc* pAcc = pSt->aAcc + pSt->uAcc++;
		pM->pAcc = pAcc;
		pAcc->pIn = pM->pIn;
		pAcc->pOut = pM->pOut;
		pAcc->bCollapse = pM->bCollapse;
		pAcc->nOp = (pM->pIn == pSt->pTime) ? OP_BINTIME : OP_MEAN;
		if((nRet = _initAcc(pAcc, (size_t)nItems, pM->bCollapse ? 1 : (size_t)nItems, pSt->uSlots)) != 0)
			goto FAIL;
	}

	/* Dimensions and variables, plus requested statistics on each data
	   dimension's main variable */
	for(int iType = DASDIMTYPE_COORD; iType <= DASDIMTYPE_DATA; ++iType){
		for(size_t uD = 0; uD < DasDs_numDims(pDsIn, iType); ++uD){
			DasDim* pDimIn = DasDs_dimAt(pDsIn, uD, iType);
			DasDim* pDimOut = DasDs_makeDim(pDsOut, iType, DasDim_physDim(pDimIn), DasDim_name(pDimIn));
			if(pDimOut == NULL){ nRet = PERR; goto FAIL; }
			DasDesc_copyIn((DasDesc*)pDimOut, (DasDesc*)pDimIn);
			DasDim_setAxesFrom(pDimOut, pDimIn);
			DasVar* pPoint = DasDim_pointVar(pDimIn);

			for(size_t uV = 0; uV < DasDim_numVars(pDimIn); ++uV){
				DasVar* pVar = DasDim_varAt(pDimIn, uV);
				const char* sRole = DasDim_roleAt(pDimIn, uV);
				if(pVar == pOffVar) continue;

				AryMap* pM = DasVar_hasAry(pVar) ? _findMap(aMap, uArys, DasVar_ary(pVar)) : NULL;

				DasVar* pOut = _outVar(pVar, pM ? pM->pOut : NULL, bCollapse);
				if(pOut == NULL){ nRet = PERR; goto FAIL; }
				if(bCollapse && (pVar == pTimeVar)) sRole = DASDIM_ROLE_CENTER;
				if(!DasDim_addVar(pDimOut, sRole, pOut)){ dec_DasVar(pOut); nRet = PERR; goto FAIL; }

				if((pM == NULL) || (pM->pAcc == NULL)) continue;
				if(pM->pAcc->nOp != OP_BINTIME) pM->pAcc->nOp = _opForRole(sRole);
				if(iType != DASDIMTYPE_DATA) continue;

				_validRange(pDimIn, DasAry_units(pM->pIn), &(pM->pAcc->rLo), &(pM->pAcc->rHi));

				if((pVar != pPoint) || _isTimeAry(pM->pIn)) continue;
				Acc* pA = pM->pAcc;
				if(pCtx->bRange){
					if((nRet = _addStat(pDsOut, pDimOut, pVar, pM, DASDIM_ROLE_MIN, "min", &(pA->pMin), bCollapse)) != 0) goto FAIL;
					if((nRet = _addStat(pDsOut, pDimOut, pVar, pM, DASDIM_ROLE_MAX, "max", &(pA->pMax), bCollapse)) != 0) goto FAIL;
				}
				if(pCtx->bStdDev)
					if((nRet = _addStat(pDsOut, pDimOut, pVar, pM, DASDIM_ROLE_STD_DEV, "std", &(pA->pStd), bCollapse)) != 0) goto FAIL;
				if(pCtx->bCount)
					if((nRet = _addStat(pDsOut, pDimOut, pVar, pM, DASDIM_ROLE_COUNT, "count", &(pA->pCnt), bCollapse)) != 0) goto FAIL;
			}
			if(pDimIn == pTimeDim) _setResProps(pCtx, pDimOut);
		}
	}

	/* Codecs go in header order, the library checks */
	for(int iType = DASDIMTYPE_COORD; iType <= DASDIMTYPE_DATA; ++iType){
		for(size_t uD = 0; uD < DasDs_numDims(pDsOut, iType); ++uD){
			DasDim* pDim = DasDs_dimAt(pDsOut, uD, iType);
			for(size_t uV = 0; uV < DasDim_numVars(pDim); ++uV){
				DasAry* pAry = DasVar_ary(DasDim_varAt(pDim, uV));
				DasCodec* pHave;
				int nHave;
				if((pAry == NULL) || (DasDs_codecFor(pDsOut, DasAry_id(pAry), &pHave, &nHave) == 1))
					continue;
				if((nRet = _makeCodec(pDsIn, pDsOut, pAry, aMap, uArys, pSt)) != DAS_OKAY)
					goto FAIL;
			}
		}
	}

	free(aMap);
	pSt->pDsOut = pDsOut;
	return DAS_OKAY;

FAIL:
	free(aMap);
	del_DasDesc((DasDesc*)pDsOut);
	return (nRet == DAS_OKAY) ? PERR : nRet;
}

static void _freeState(DsState* pSt)
{
	for(size_t u = 0; u < pSt->uAcc; ++u){
		free(pSt->aAcc[u].aStats);
		free(pSt->aAcc[u].aVal);
		free(pSt->aAcc[u].pRec);
	}
	free(pSt->aAcc);
	free(pSt->aSlotBin);
	free(pSt);
}

/* ************************************************************************* */
/* Stream handlers */

das_errcode onStream(DasStream* pSdIn, void* pUser)
{
	Context* pCtx = (Context*)pUser;

	if(DasStream_ver(pSdIn) == DASSTREAMVER_2_2)
		return daserrf(PERR,
			"Input is a das v%s stream.  das3_bin_avgsec reduces das3 streams, "
			"run das2_bin_avgsec to reduce das2 streams.",
			DasStream_verToStr(DASSTREAMVER_2_2)
		);

	pCtx->pSdOut = new_DasStream_copy(pSdIn);
	if(pCtx->pSdOut == NULL) return PERR;

	/* CDF convention, reduced data are key parameters, not high resolution */
	if(DasDesc_has((DasDesc*)pCtx->pSdOut, "Data_type"))
		DasDesc_setVal((DasDesc*)pCtx->pSdOut, "Data_type", "K0>Key Parameter");

	return DasIO_writeDesc(pCtx->pOut, (DasDesc*)pCtx->pSdOut, 0);
}

das_errcode onDs(DasDs* pDsIn, int nPktId, void* pUser)
{
	Context* pCtx = (Context*)pUser;
	das_errcode nRet;

	/* A new dataset on an ID in use: the old one's last bin goes out first */
	for(DsState* pSt = pCtx->pStates; pSt != NULL; pSt = pSt->pNext){
		if(pSt->bActive && (pSt->nPktId == nPktId)){
			if((nRet = _closeBins(pCtx, pSt, true)) != DAS_OKAY) return nRet;
			pSt->bActive = false;
		}
	}

	DsState* pSt = (DsState*)calloc(1, sizeof(DsState));
	if(pSt == NULL) return daserr(PERR, "Out of memory");
	pSt->nPktId = nPktId;
	pSt->bActive = true;

	/* Creation order, so partial bins flush in the order datasets appeared */
	DsState** ppEnd = &(pCtx->pStates);
	while(*ppEnd != NULL) ppEnd = &((*ppEnd)->pNext);
	*ppEnd = pSt;
	DasDesc_setUser((DasDesc*)pDsIn, pSt);

	if((nRet = _buildOut(pCtx, pDsIn, pSt)) != DAS_OKAY) return nRet;

	if(pSt->bPass)
		return DasIO_writeDesc(pCtx->pOut, (DasDesc*)pDsIn, nPktId);

	if((nRet = DasStream_addDesc(pCtx->pSdOut, (DasDesc*)pSt->pDsOut, nPktId)) != DAS_OKAY){
		del_DasDesc((DasDesc*)pSt->pDsOut);
		pSt->pDsOut = NULL;
		return nRet;
	}
	return DasIO_writeDesc(pCtx->pOut, (DasDesc*)pSt->pDsOut, nPktId);
}

/* Datasets without a time axis go through as they came */
das_errcode onRawData(DasDesc* pDesc, const DasBuf* pBuf, int nPktId, void* pUser)
{
	if(DasDesc_type(pDesc) != DASDESCTYPE_DS) return DAS_OKAY;
	DsState* pSt = (DsState*)DasDesc_user(pDesc);
	if((pSt == NULL) || !pSt->bPass) return DAS_OKAY;

	size_t uLen = 0;
	const uint8_t* pData = DasBuf_data(pBuf, &uLen);
	return DasIO_writePktBytes(((Context*)pUser)->pOut, nPktId, pData, uLen);
}

das_errcode onDsData(DasDs* pDsIn, int nPktId, void* pUser)
{
	Context* pCtx = (Context*)pUser;
	DsState* pSt = (DsState*)DasDesc_user((DasDesc*)pDsIn);
	if((pSt == NULL) || pSt->bPass) return DAS_OKAY;

	das_errcode nRet;
	ptrdiff_t nRecs = (ptrdiff_t)DasAry_lengthIn(pSt->pTime, 0, NULL);
	for(ptrdiff_t iRec = 0; iRec < nRecs; ++iRec){
		ptrdiff_t nVals = 0;
		const uint8_t* pVal = DasAry_valsIn(pSt->pTime, DasAry_vt(pSt->pTime), 1, &iRec, &nVals);
		if((pVal == NULL) || (nVals < 1)) continue;
		const uint8_t* pFill = DasAry_fill(pSt->pTime);
		if((pFill != NULL) && (memcmp(pVal, pFill, DasAry_valSize(pSt->pTime)) == 0))
			continue;   /* a record with no time can't be binned */

		double rTime = _readVal(pSt->pTime, pVal);
		if(!isfinite(rTime)) continue;

		if(!pCtx->bAnchor){
			DasTime dt;
			DasTime_fromPoint(&dt, rTime, DASUNITS_US2000);
			dt.hour = 0; dt.minute = 0; dt.second = 0.0;
			pCtx->rAnchor = DasTime_toPoint(&dt, DASUNITS_US2000);
			pCtx->bAnchor = true;
		}

		if(!pSt->bClosed && !pSt->bOpen) pSt->rNewest = rTime;
		if(rTime > pSt->rNewest) pSt->rNewest = rTime;
		if((nRet = _closeBins(pCtx, pSt, false)) != DAS_OKAY) return nRet;

		/* A record for a bin that is already written, or that would be by now */
		int64_t nBin = (int64_t)floor((rTime - pCtx->rAnchor) / pCtx->rBinUs);
		double rEnd = pCtx->rAnchor + (double)(nBin + 1)*pCtx->rBinUs;
		if((pSt->bClosed && (nBin <= pSt->nClosed)) ||
		   (rEnd + pCtx->rWindowUs <= pSt->rNewest)){
			DasTime dt;
			char sTime[64];
			DasTime_fromPoint(&dt, rTime, DASUNITS_US2000);
			DasTime_toIsoC(&dt, 3, sTime, sizeof(sTime));
			return daserrf(PERR, "Dataset %s: the record at %s is out of time order, "
				"its bin closed %.3f s earlier.  Use -w to wait longer for late records.",
				DasDs_name(pDsIn), sTime, (pSt->rNewest - rEnd - pCtx->rWindowUs)*1.0e-6
			);
		}

		size_t uSlot = _slotOf(pSt, nBin);
		if(pSt->aSlotBin[uSlot] != nBin){
			if(pSt->aSlotBin[uSlot] != BIN_NONE)
				return daserrf(PERR, "Logic error, bin %" PRId64 " found slot %zu in use",
					nBin, uSlot);
			pSt->aSlotBin[uSlot] = nBin;
		}
		if(!pSt->bOpen){
			pSt->nLo = pSt->nHi = nBin;
			pSt->bOpen = true;
		}
		else{
			if(nBin < pSt->nLo) pSt->nLo = nBin;
			if(nBin > pSt->nHi) pSt->nHi = nBin;
		}

		for(size_t u = 0; u < pSt->uAcc; ++u){
			if(pSt->aAcc[u].nOp == OP_BINTIME) continue;
			if((nRet = _accRec(pSt->aAcc + u, iRec, uSlot)) != DAS_OKAY) return nRet;
		}
	}
	return DAS_OKAY;
}

das_errcode onComment(DasStream* pSd, const DasComment* pCmt, void* pUser)
{
	const char* sType = DasComment_get(pCmt, "type");
	if((sType != NULL) &&
	   ((strcmp(sType, "taskProgress") == 0) || (strcmp(sType, "taskSize") == 0)))
		return DAS_OKAY;
	return DasIO_comment(((Context*)pUser)->pOut, pCmt);
}

/* Partial bins go out before the stream ends, however it ends */
das_errcode onClose(DasStream* pSdIn, const DasExcept* pExcept, void* pUser)
{
	Context* pCtx = (Context*)pUser;
	das_errcode nRet;
	for(DsState* pSt = pCtx->pStates; pSt != NULL; pSt = pSt->pNext)
		if(pSt->bActive && ((nRet = _closeBins(pCtx, pSt, true)) != DAS_OKAY)) return nRet;

	if(pExcept == NULL){
		DasIO_close(pCtx->pOut);
		return DAS_OKAY;
	}
	DasIO_exception(pCtx->pOut, pExcept);
	return (DasExcept_type(pExcept) == DASEXCEPTTYPE_NO_DATA) ? DAS_OKAY : PERR;
}

/* ************************************************************************* */

int main(int argc, char** argv)
{
	daslib_init(argv[0], DASERRDISP_EXIT, DASLOG_WARN, NULL);

	Context ctx;
	memset(&ctx, 0, sizeof(Context));
	char sLevel[16] = {'\0'};
	char sBegin[64] = {'\0'};
	char sWindow[32] = {'\0'};
	const char* sBinSec = NULL;

	for(int i = 1; i < argc; ++i){
		if(dasarg_isOpt(argv[i], "-h", "--help", NULL)){ prnHelp(); return 0; }
		if(dasarg_isOpt(argv[i], "-r", NULL, NULL)){ ctx.bRange = true; continue; }
		if(dasarg_isOpt(argv[i], "-s", NULL, NULL)){ ctx.bStdDev = true; continue; }
		if(dasarg_isOpt(argv[i], "-p", NULL, NULL)) continue;
		if(dasarg_isOpt(argv[i], "-c", "--count", NULL)){ ctx.bCount = true; continue; }
		if(dasarg_getOptVal(argv, argc, "-l", "--log=", &i, sLevel, sizeof(sLevel))) continue;
		if(dasarg_getOptVal(argv, argc, "-b", NULL, &i, sBegin, sizeof(sBegin))) continue;
		if(dasarg_getOptVal(argv, argc, "-w", "--window=", &i, sWindow, sizeof(sWindow))) continue;
		if(argv[i][0] == '-')
			return daserrf(PERR, "Unknown option '%s', use -h for help", argv[i]);
		if(sBinSec != NULL)
			return daserrf(PERR, "Only one BIN_SECONDS may be given, use -h for help");
		sBinSec = argv[i];
	}
	if(sLevel[0] != '\0') daslog_setLevel(daslog_levelFromStr(sLevel));

	if(sBinSec == NULL){
		fprintf(stderr, "Usage: %s [-r] [-s] [-b BEGIN] BIN_SECONDS\n"
			"Issue %s -h for more info.\n", PROG, PROG);
		return PERR;
	}
	if(!dasstr_toDouble(sBinSec, &ctx.rBinSec) || !(ctx.rBinSec > 0.0))
		return daserrf(PERR, "Bin width '%s' is not a positive number of seconds", sBinSec);
	ctx.rBinUs = ctx.rBinSec * 1.0e6;

	if(sWindow[0] != '\0'){
		if(!dasstr_toDouble(sWindow, &ctx.rWindowSec) || (ctx.rWindowSec < 0.0))
			return daserrf(PERR, "Window '%s' is not zero or a positive number of seconds", sWindow);
		ctx.rWindowUs = ctx.rWindowSec * 1.0e6;
	}

	if(sBegin[0] != '\0'){
		DasTime dt;
		if(!DasTime_fromStr(&dt, sBegin))
			return daserrf(PERR, "Couldn't read '%s' as a date-time", sBegin);
		ctx.rAnchor = DasTime_toPoint(&dt, DASUNITS_US2000);
		ctx.bAnchor = true;
	}

	ctx.pOut = new_DasIO(PROG, new_DasXport_stdout(), "3");
	DasIO* pIn = new_DasIO(PROG, new_DasXport_stdin(), NULL);
	DasIO_setModel(pIn, DASIOMODEL_V3);

	DasIOProc proc;
	init_DasIOProc(&proc, &ctx);
	proc.onStream  = onStream;
	proc.onDs      = onDs;
	proc.onDsData  = onDsData;
	proc.onRawData = onRawData;
	proc.onComment = onComment;
	proc.onClose   = onClose;
	DasIO_addProc(pIn, &proc);

	int nRet = DasIO_readAll(pIn);

	del_DasIO(pIn);
	if(ctx.pSdOut != NULL) del_DasDesc((DasDesc*)ctx.pSdOut);
	del_DasIO(ctx.pOut);
	while(ctx.pStates != NULL){
		DsState* pNext = ctx.pStates->pNext;
		_freeState(ctx.pStates);
		ctx.pStates = pNext;
	}
	return nRet;
}
