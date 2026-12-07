/* Copyright (C) 2004-2026 Chris Piker  <chris-piker@uiowa.edu>
 *                          Jeremy Faden <jeremy-faden@uiowa.edu>
 *                          Edward West  <edward-west@uiowa.edu>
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

/* File:   das1ToDas2.c
 * Author: Jeremy, Ed, Chris
 *
 * Created on March 19, 2004, 12:37 PM
 * 
 * Modified on October 20, 2004 (eew)
 *    -yUnits can be specified on the command line.
 *
 * Modified on Nov. ??, 2013 (cwp), added byte swapping for linux version
 *
 * Modified on Dec. 10, 2014 (cwp), updated to match refactored Das2StreamUtil
 *     library
 * 
 * Heavily Modified Jan. 16, 2014(cwp)
 *    1. Added help text
 *    2. Added support for X,Y,Z streams
 *    3. Added support for non-time X axis
 *    4. Got rid of Perl dependency
 *    5. Added coping of more meta-data from DSDF to das2 stream
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <ctype.h>

#ifdef _WIN32
#define strcasecmp _stricmp
#define popen      _popen
#define pclose     _pclose
#else
#include <strings.h>
#include <sys/wait.h>
#endif

#include <das3/core.h>
#include <das3/dsdf.h>


const char* g_sMyName = NULL;           /* Prog name */
double g_xBaseUs2000 = -1.0;            /* Start time in us2000 (if needed)   */

char* startTime = NULL;
char* endTime = NULL;
char* params = NULL;

/* ************************************************************************* */
/* Is this an Ephemeris Reader or not */
bool requiresInterval(DasDesc* pDsdf)
{
	if( ! DasDesc_has(pDsdf, "form") ) return false;
	if( strcmp(DasDesc_val(pDsdf, "form" ), "x_multi_y") != 0 ) return false;
	if( ! DasDesc_has(pDsdf, "items") ) return false;
	
	return true;
}

/* ************************************************************************* */
/* das2 and das3 DSDFs say what stream type their reader writes, das1 DSDFs
   have no such key.  Returns the type a DSDF claims, or NULL for das1. */
const char* otherStreamType(const DasDesc* pDsdf)
{
	const char* aKey[]  = {"das2Stream", "das3Stream", "qstream"};
	const char* aType[] = {"das2",       "das3",       "QStream"};
	size_t uProps = DasDesc_numProps(pDsdf);
	for(size_t u = 0; u < uProps; ++u){
		const char* sName = DasDesc_propNameAt(pDsdf, u);
		if(sName == NULL) continue;
		for(int i = 0; i < 3; ++i){
			if(strcasecmp(sName, aKey[i]) != 0) continue;
			const char* sVal = DasDesc_valAt(pDsdf, u);
			if(sVal == NULL) continue;
			char c = (char)tolower((unsigned char)sVal[0]);
			if((c == '1') || (c == 't') || (c == 'y')) return aType[i];
		}
	}
	return NULL;
}

/* ************************************************************************* */
/* Converting DSDFs to Packet Structure */

/* DSDF units are input.  A missing key takes sDefault (NULL for
   dimensionless), and text that doesn't parse is dimensionless;
   DasUnits_fromStr() has already said why.  The labels built from the raw text
   still carry it.  Das1 X was always time and its units always defaulted to
   seconds, so callers pass "s" for x_unit. */
static DasUnits _dsdfUnits(
	const DasDesc* pDsdf, const char* sKey, const char* sDefault
){
	const char* sText = DasDesc_val(pDsdf, sKey);
	if(sText == NULL) sText = sDefault;
	if(sText == NULL) return DASUNITS_DIMENSIONLESS;

	DasUnits units = DasUnits_fromStr(sText);
	if(units == NULL){
		daslog_warnf("DSDF %s '%s' sent as dimensionless", sKey, sText);
		return DASUNITS_DIMENSIONLESS;
	}
	return units;
}

DasPlane* _mkXPlane(DasDesc* pSd, DasDesc* pDsdf, const char* sDsdfFile)
{
	const char* pXName = NULL;
	const char* pXUnit = NULL;
	DasEnc* pEnc = NULL;
	DasUnits     xUnits = NULL;
	char sXLabel[128] = {'u','n','l','a','b','e','l','e','d','\0'};
	DasPlane* pX = NULL;
	
	if( (pXName = DasDesc_val(pDsdf, "x_parameter")) == NULL) pXName = "time";
	if( (pXUnit = DasDesc_val(pDsdf, "x_unit")) == NULL) pXUnit = "s";
	
	if(strcasecmp(pXName, "time") == 0){
		pEnc = new_DasEnc(DAS2DT_HOST_REAL, 8, NULL);
		xUnits = DASUNITS_US2000;
		strcpy(sXLabel, "Time");
	}
	else{
		pEnc = new_DasEnc(DAS2DT_HOST_REAL, 4, NULL);
		xUnits = _dsdfUnits(pDsdf, "x_unit", pXUnit);
		if(DasDesc_val(pDsdf, "x_unit") != NULL)
			snprintf(sXLabel, 128, "%s (%s)",  pXName, DasDesc_val(pDsdf, "x_unit"));
		else
			strcpy(sXLabel, pXName);
	}

	pX = new_DasPlane(DASPLANETYPE_X, NULL, pEnc, xUnits);
	
	sXLabel[0] = toupper(sXLabel[0]);  /* Bill likes initial caps on labels */
	DasDesc_setProp(pSd, "String", "xLabel", sXLabel);
	return pX;
}

const char* _nameFromLbl( const char* pLabel, char* sName, size_t uLen){
	
	if(pLabel == NULL) return NULL;
	
	size_t uLblLen = strlen(pLabel);
	size_t v = 0;
	bool bInFmt = false;
	bool bOutUpper = true;
	for(size_t u = 0; u < uLblLen; u++ ){
		
		if(bInFmt){
			if(pLabel[u] == 'N') bOutUpper = true;
			else bOutUpper = false;
			bInFmt = false;
		}
		else{
			if(pLabel[u] == '!'){ 
				bInFmt = true;
			}
			else{
				if(bOutUpper) sName[v] = toupper(pLabel[u]);
				else sName[v] = tolower(pLabel[u]);
				v++;
				if(v == uLen - 1) break;
			}
		}
	}
	
	sName[v] = '\0';
	return sName;
}

/* Plane names must match [a-zA-Z][a-zA-Z0-9_.]*, but DSDF labels and
   parameter names are free text, such as 'Io Phase'.  Runs of other
   characters become one '_', and a leading non-letter gets a 'p' ahead of
   it.  Returns NULL if nothing usable is left, so the caller can pick a
   name of its own. */
static const char* _planeName(const char* sIn, char* sOut, size_t uLen)
{
	if((sIn == NULL)||(uLen < 3)) return NULL;
	size_t v = 0;
	for(const char* p = sIn; (*p != '\0')&&(v < uLen - 1); ++p){
		unsigned char c = (unsigned char)*p;
		if(isalnum(c)||(c == '_')||(c == '.')){
			if((v == 0)&&(!isalpha(c))) sOut[v++] = 'p';
			if(v < uLen - 1) sOut[v++] = (char)c;
		}
		else if((v > 0)&&(sOut[v-1] != '_'))
			sOut[v++] = '_';
	}
	while((v > 0)&&(sOut[v-1] == '_')) --v;
	sOut[v] = '\0';
	return (v > 0) ? sOut : NULL;
}

/* The stream descriptor is used to add some labels into the stream header,
 * nothing more. */
DasPkt* createPktDesc(
	DasDesc* pSd, DasDesc* pDsdf, const char* sDsdfFile
){	
	DasPkt* pPkt = NULL;
	DasPlane* pPlane = NULL;
	DasEnc* pEnc4 = new_DasEnc(DAS2DT_HOST_REAL, 4, NULL);
	const char* sForm = NULL;
	
	DasUnits     yUnits = NULL;
	const char* pYName = NULL;
	char sYLabel[128] = {'u','n','l','a','b','e','l','e','d','\0'};
	
	int nItems = 0;
	char sKey[64]  = {'\0'};
	const char* pLabel = NULL;
	char sYName[128] = {'\0'};
	
	DasUnits     zUnits = NULL;
	const char* pZName = NULL;
	char sZName[64] = {'\0'};
	char sZLabel[128] = {'u','n','l','a','b','e','l','e','d','\0'};
	
	double* pYTags = NULL;
	size_t  uYTags = 0;
	
	/* Handle X Axis and label*/
	pPkt = new_DasPkt();
	if((pPlane = _mkXPlane(pSd, pDsdf, sDsdfFile)) == NULL) return NULL;
	DasPkt_addPlane(pPkt, pPlane);
	
	
	/* Trigger making the various Y descriptors off the form value */
	if(!DasDesc_has(pDsdf, "form")){
		daserrf(112, "ERROR: form parameter not specified in %s", sDsdfFile);
		return NULL;
	}
	sForm = DasDesc_val(pDsdf, "form" );
	
	
	/* Generic Y Stuff */
	yUnits = _dsdfUnits(pDsdf, "y_unit", NULL);
	if((pYName = DasDesc_val(pDsdf, "y_parameter")) == NULL) pYName = "y";
	if(DasDesc_val(pDsdf, "y_unit") != NULL)
		snprintf(sYLabel, 128, "%s (%s)", pYName, DasDesc_val(pDsdf, "y_unit"));
	else
		strncpy(sYLabel, pYName, 128);
	sYLabel[0] = toupper(sYLabel[0]);  /* Bill likes initial caps on labels */
	DasDesc_setProp(pSd, "String", "yLabel", sYLabel);
	
	/* X-MULIT-Y */
	if(strcmp(sForm, "x_multi_y") == 0){
		int nHas = DasDesc_valInt(pDsdf, "items", &nItems);
		if(nHas == 0)
			nHas = DasDesc_valInt(pDsdf, "ny", &nItems);
		if(nHas < 0)
			return NULL;   /* unreadable value, already logged */
		if(nHas == 0){
			daserrf(112, "[%s] ERROR: Can't determine number of Y vectors from"
					     "DSDF file %s", g_sMyName, sDsdfFile);
			return NULL;
		}
		
		if(nItems == 1){
			if(_planeName(pYName, sYName, 64) == NULL) strcpy(sYName, "y");
			pPlane = new_DasPlane(DASPLANETYPE_Y, sYName, new_DasEnc_copy(pEnc4), yUnits);
			DasPkt_addPlane(pPkt, pPlane);
		}
		else{
			for(int i = 0; i < nItems; i++){
				sprintf(sKey, "label(%d)", i);
				pLabel = DasDesc_val(pDsdf, sKey);
				
				char sUpper[64];
				if(_planeName(_nameFromLbl(pLabel, sUpper, 64), sYName, 64) == NULL)
					snprintf(sYName, 63, "plane_%d", i );
				
				pPlane = new_DasPlane(DASPLANETYPE_Y, sYName, new_DasEnc_copy(pEnc4), yUnits);
				
				if(pLabel != NULL)
					DasDesc_setProp((DasDesc*)pPlane, "String", "yLabel", pLabel);
				
				DasPkt_addPlane(pPkt, pPlane);
			}
		}
		return pPkt;
	}
	
	
	/* Generic Z Stuff */
	zUnits = _dsdfUnits(pDsdf, "z_unit", NULL);
	if((pZName = DasDesc_val(pDsdf, "z_parameter")) == NULL) pZName = "z";
	if(DasDesc_val(pDsdf, "z_unit") != NULL)
		snprintf(sZLabel, 128, "%s (%s)", pZName, DasDesc_val(pDsdf, "z_unit"));
	else
		strncpy(sZLabel, pZName, 128);
	sZLabel[0] = toupper(sZLabel[0]);  /* Bill likes initial caps on labels */
	DasDesc_setProp(pSd, "String", "zLabel", sZLabel);
	if(_planeName(pZName, sZName, 64) == NULL) strcpy(sZName, "z");
	
	/* X-TAGGED-Y-SCAN */
	if(strcmp(sForm, "x_tagged_y_scan") == 0){	
		if(!DasDesc_has(pDsdf, "y_coordinate")){
			daserrf(112, "y_coordinate missing in dsdf file %s", sDsdfFile);
			return NULL;
		}
		pYTags = dasdsdf_newDoubles(DasDesc_val(pDsdf, "y_coordinate"), &uYTags);
		pPlane = new_DasPlane_yscan(sZName, new_DasEnc_copy(pEnc4), zUnits, uYTags, 
		                             NULL, pYTags, yUnits);
		DasDesc_setProp((DasDesc*)pPlane, "String", "yLabel", sYLabel);
		DasDesc_setProp((DasDesc*)pPlane, "String", "zLabel", sZLabel);
		DasPkt_addPlane(pPkt, pPlane);
		return pPkt;
	}
	
	/* X-Y-Z SCATTER */
	if(strcmp(sForm, "x_y_z") == 0){
		if(_planeName(pYName, sYName, 64) == NULL) strcpy(sYName, "y");
		pPlane = new_DasPlane(DASPLANETYPE_Y, sYName, new_DasEnc_copy(pEnc4), yUnits);
		DasPkt_addPlane(pPkt, pPlane);
	
		pPlane = new_DasPlane(DASPLANETYPE_Z, sZName, new_DasEnc_copy(pEnc4), zUnits);
		DasPkt_addPlane(pPkt, pPlane);
		return pPkt;
	}

	daserrf(112, "Couldn't determine the packet layout: form = '%s'", sForm);
	return NULL;
}

void addStreamProps(const DasDesc* pDsdf, DasStream* pSdOut)
{
	size_t uProps = DasDesc_numProps(pDsdf);
	const char* sVal = NULL;
	DasUnits unit = NULL;
	DasDesc* pSh = (DasDesc*)pSdOut;
	
	/* Consumed building the packet header, or meaningful only to das1.  The
	   label(N) keys, one per x_multi_y item, are skipped by prefix below. */
	const char* psIgnore[] = {
		"form", "reader", "x_parameter", "x_unit", "y_parameter", "y_unit",
		"y_coordinate", "z_parameter", "z_unit", "items", "ny", "format",
		"exampleRange", "exampleInterval"
	};
	const size_t uIgnore = sizeof(psIgnore) / sizeof(psIgnore[0]);
	
	/* All */
	size_t u = 0;
	const char* sName = NULL;
	size_t v = 0;
	bool bIgnore = false;
	for(u = 0; u < uProps; u++){
		bIgnore = false;
		if( (sName = DasDesc_propNameAt(pDsdf, u)) == NULL) continue;
		if(strncmp(sName, "label(", 6) == 0) continue;
		for(v = 0; v < uIgnore; v++){
			if(strcmp(sName, psIgnore[v]) == 0){
				bIgnore = true;
				break;
			}
		}
		
		if(bIgnore) continue;
		
		sVal = DasDesc_valAt(pDsdf, u);
		
		if(strcmp(sName, "x_sample_width") == 0){
			unit = _dsdfUnits(pDsdf, "x_unit", "s");
			DasDesc_setValDatum(pSh, "xTagWidth", atof(sVal), unit);
			continue;
		}
		if(strcmp(sName, "y_sample_width") == 0){
			if( DasDesc_val(pDsdf, "y_unit") != NULL){
				unit = _dsdfUnits(pDsdf, "y_unit", NULL);
				DasDesc_setValDatum(pSh, "yTagWidth", atof(sVal), unit);
			}
			continue;
		}
		if(strcmp(sName, "y_fill") == 0){
			DasDesc_setProp(pSh, "double", "yFill", sVal);
			continue;
		}
		if(strcmp(sName, "z_fill") == 0){
			DasDesc_setProp(pSh, "double", "zFill", sVal);
			continue;
		}
		if(strcmp(sName, "description") == 0){
			DasDesc_setProp(pSh, "String", "title", sVal);
			continue;
		}
		
		/* And the catch all */
		DasDesc_setProp(pSh, "String", sName, sVal);
	}
}

/* ************************************************************************* */
/* Drop-in fread replacement that handles byte swapping is needed, assumes
   input is in big-endian format (Das1 is defined to be big endian) 
	
	WARNING: This WILL NOT WORK for structures, but writing binary structures
	         to disk is begging for IOerrors anyway.
	*/
int read_n_swap(void* pDest, size_t nItems, size_t szItem, FILE* pFile)
{
#ifdef DASHOST_LSB_FIRST
	size_t i = 0;
	size_t j = 0;
	unsigned char abyte;
	char* _pDest = (char*)pDest;

	nItems = fread(pDest, szItem, nItems, pFile);
	
	/* Since 1 byte items result in the inner loop not running, this is 
	   safe for single byte items, though it does waste processor time. */
	
	for(i = 0; i < nItems; i++){
		
		for(j = 0; j < (szItem/2); j++){
		
			/* Save the low byte */
			abyte = 	*(_pDest + i*szItem + j);
			
			/* Copy the high byte low */
			*(_pDest + i*szItem +j) = *(_pDest + (i+1)*szItem - 1 - j);
					
			/* Set a new high byte */
			*(_pDest + (i+1)*szItem - 1 - j) = abyte;
		}
	}
	
	return nItems;
	
#else
	/* If were on a big-endian machine, just use the native call */
	return fread(pDest, szItem, nItems, pFile);
#endif
	
}

/* ************************************************************************* */
/* Sending Das1 data */

/* Append one argument to a shell command, quoted so the reader gets it as one
   argument whatever it holds: a server's query parameter may have spaces,
   and must not be able to run anything.  cmd.exe has no single quotes.
   Needs room for 4 bytes per character of sArg plus 3.  The first uLen
   bytes of sArg are used. */
static void _addArg(char* sCmd, const char* sArg, size_t uLen)
{
	char* p = sCmd + strlen(sCmd);
	const char* pEnd = sArg + uLen;
	*p++ = ' ';
#ifdef _WIN32
	*p++ = '"';
	for(; sArg < pEnd; ++sArg){
		if(*sArg == '"') *p++ = '\\';
		*p++ = *sArg;
	}
	*p++ = '"';
#else
	*p++ = '\'';
	for(; sArg < pEnd; ++sArg){
		if(*sArg == '\''){ memcpy(p, "'\\''", 4); p += 4; }
		else *p++ = *sArg;
	}
	*p++ = '\'';
#endif
	*p = '\0';
}

/* Das1 servers handed PARAMs to readers unquoted, so the shell split them at
   whitespace.  Keep that split, but quote each word.  Needs room for 6 bytes
   per character of sArg plus 3, a word costs 3 more than its quoted text. */
static void _addWords(char* sCmd, const char* sArg)
{
	while(*sArg != '\0'){
		while(isspace((unsigned char)*sArg)) ++sArg;
		const char* pWord = sArg;
		while((*sArg != '\0') && !isspace((unsigned char)*sArg)) ++sArg;
		if(sArg > pWord) _addArg(sCmd, pWord, (size_t)(sArg - pWord));
	}
}

/* Run the reader.  sRdr is the DSDF 'reader' value, used as written since it
   may carry arguments of its own, such as the target number of an ephemeris
   reader.  Only ephemeris readers get an interval:

      READER [INTERVAL] BEGIN END [PARAM ...]
*/
FILE* openReader(
	const char* sRdr, const char* sInterval, const char* sBeg, const char* sEnd,
	char** aParams, int nParams
){
	size_t uLen = strlen(sRdr) + 1;
	if(sInterval != NULL) uLen += 4*strlen(sInterval) + 3;
	uLen += 4*strlen(sBeg) + 3 + 4*strlen(sEnd) + 3;
	for(int i = 0; i < nParams; ++i) uLen += 6*strlen(aParams[i]) + 3;

	char* sCmd = (char*)calloc(uLen, sizeof(char));
	strcpy(sCmd, sRdr);

	if(sInterval != NULL) _addArg(sCmd, sInterval, strlen(sInterval));
	_addArg(sCmd, sBeg, strlen(sBeg));
	_addArg(sCmd, sEnd, strlen(sEnd));
	for(int i = 0; i < nParams; ++i) _addWords(sCmd, aParams[i]);

	fprintf(stderr, "[%s] exec: %s\n", g_sMyName, sCmd);
	FILE* pCmd = popen(sCmd, "r");
	free(sCmd);

	return pCmd;
}

das_errcode das1ToDas2(FILE* pIn, DasPkt* pPkt, DasIO* pIoOut)
{
	size_t uTotItems = 0;
	bool g_bXIsTime = false;
	size_t uPlane = 0;
	
	float* pVals = NULL;
	size_t uVal = 0;
	
	DasPlane* pPlane = NULL;
	size_t uItems = 0;
	size_t u = 0;
	
	int nRet = 0;
	 
	/* Items to read is sum of all plane's items + 1, get type of X axis while
	 * we're iterating */
	uTotItems = 0;
	for(uPlane = 0; uPlane < DasPkt_numPlanes(pPkt); uPlane++){
		pPlane = DasPkt_planeAt(pPkt, uPlane);
		uTotItems += DasPlane_numItems(pPlane);
		if((DasPlane_type(pPlane) == DASPLANETYPE_X) && 
		   (strcmp(DasPlane_units(pPlane), DASUNITS_US2000) == 0) )
			g_bXIsTime = true;
	}

	pVals = (float*)malloc(sizeof(float) * ( uTotItems ));

	while(read_n_swap( pVals, uTotItems,  sizeof(float), pIn)){
		uVal = 0;
		
		for(uPlane = 0; uPlane < DasPkt_numPlanes(pPkt); uPlane++){
			pPlane = DasPkt_planeAt(pPkt, uPlane);
			uItems = DasPlane_numItems(pPlane);
			
			if((DasPlane_type(pPlane) == DASPLANETYPE_X)&&(g_bXIsTime)){
				DasPlane_setValAt(pPlane, 0, g_xBaseUs2000 + pVals[uVal] * 1e6);
				uVal++;
			}
			else{
				for(u = 0; u < uItems; u++){
					DasPlane_setValAt(pPlane, u, pVals[uVal]);
					uVal++;
				}
			}
		}
		if((nRet = DasIO_writeData(pIoOut, (DasDesc*)pPkt, 1)) != 0) return nRet;  /* the only packet, see main */
	}
	
	free(pVals);
	return nRet;
}

/*****************************************************************************/
/* main, and argument helpers */


void prnHelp()
{
	fprintf(stderr, 
"SYNOPSIS:\n"
"   das2_from_das1 - Run a Das1 reader and convert the output to a Das2 Stream\n"
"\n"
"USAGE:\n"
"   das2_from_das1 DSDF_FILE BEGIN END [PARAM ...]\n"
"   das2_from_das1 DSDF_FILE INTERVAL BEGIN END [PARAM ...]\n"
"\n"
"DESCRIPTION:\n"
"   das2_from_das1 builds a stream header and packet header by reading the\n"
"   the Das 1 set descriptor file DSDF_FILE, it then calls the reader specified\n"
"   in DSDF_FILE.  For each record emitted by the Das1 reader a corresponding\n"
"   Das 2 data packet is emitted.  The following Das 1 form types are supported:\n"
"\n"
"      x_multi_y\n"
"      x_tagged_y_scan\n"
"      x_y_z\n"
"\n"
"  It is assumed that the X parameter emitted by all Das 1 readers is a 4-byte\n"
"  big-endian time value which is an offset in seconds from the BEGIN time.\n"
"\n"
	);
	fprintf(stderr,
"  The second form is for ephemeris readers, those whose DSDF_FILE has\n"
"  form = x_multi_y and an 'items' keyword.  They make one record every\n"
"  INTERVAL seconds, so INTERVAL is required for them.  For any other reader\n"
"  an argument after END is a PARAM.\n"
"\n"
"  The reader named in DSDF_FILE is run with the same arguments in the same\n"
"  order:\n"
"\n"
"     READER [INTERVAL] BEGIN END [PARAM ...]\n"
"\n"
"  READER is the DSDF 'reader' value as written, including any arguments it\n"
"  carries.  PARAMs are split at spaces into separate arguments for the\n"
"  reader, as das1 servers always did, but are not otherwise read by a shell.\n"
"\n"
"  The number of values in each record is taken from DSDF_FILE.  A PARAM that\n"
"  makes the reader write more or fewer values per record can not be served\n"
"  from the same DSDF_FILE, the records would be read misaligned.\n"
"\n"
"  If the reader fails, the stream ends with a ServerError exception and\n"
"  das2_from_das1 exits with a non-zero status.\n"
"\n"
"OPTIONS:\n"
"  -I path   Legacy option, accepted and ignored\n"
"\n"
"Y TAG EXPRESSIONS:\n"
"  Das1 DSDFs often give y_coordinate as an IDL expression rather than a list\n"
"  of numbers.  These are evaluated without IDL, for example:\n"
"\n"
"     findgen(1025) / (2048.0 * 140.e-3)\n"
"     [ 3.6 * ( (4.5^(1.0/32))^(0.5 + findgen(96)) ) ]\n"
"\n"
"  Numbers, findgen(N), + - * / ^, unary signs, parentheses and an outer pair\n"
"  of brackets are understood, in single precision as IDL computed them.  Any\n"
"  other IDL function stops the conversion with an error showing the text.\n"
"\n"
"  DSDF_FILE must describe a das1 reader.  One that sets das2Stream,\n"
"  das3Stream or qstream is refused.\n"
"\n"
"AUTHORS:\n"
"   chris-piker@uiowa.edu   (2015 revised)\n"
"   jeremy-faden@uiowa.edu  (original)\n"
"\n"
"SEE ALSO:\n"
"   das2_ascii, das2_to_das1\n"
"   The das 2 ICD @ http://das2.org for an introduction to the das 2 system.\n"
"\n");
}

/* Handles the options, which come before DSDF_FILE, and returns the number
   of positional arguments.  *pppPos is set to the first, DSDF_FILE.  Whether
   INTERVAL is among them is not known until the DSDF has been read. */
int parseArgs(int argc, char **argv, char*** pppPos)
{
	g_sMyName = argv[0];
	
	int i;
	/* Don't look at past arg 4 for -h or --help, they may be args meant for
	   a reader */
	for(i = 0; i < argc && i < 4; i++){
		if(strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0){
			prnHelp();
			exit(0);
		}
		if(strcmp(argv[i], "-v") == 0 || strcmp(argv[i], "--version") == 0){
			printf("das2_from_das1 (das2C %s)\n", daslib_version());
			exit(0);
		}
	}
	
	/* -I named IDL, which is no longer run.  Still taken off the command
	   line, server configurations from before 3.0.10 pass it. */
	i = 1;
	if((argc > 1) && (strcmp(argv[1], "-I") == 0)){
		if(argc < 3){
			fprintf(stderr, "No IDL binary supplied after -I argument, use -h for help\n");
			exit(13);
		}
		i = 3;
	}

	if(argc - i < 3){
		fprintf(stderr, 
			"Usage: das2_from_das1 DSDF_FILE BEGIN END [PARAMS]\n"
			"       das2_from_das1 DSDF_FILE INTERVAL BEGIN END [PARAMS]\n"
			"Help:  das2_from_das1 -h\n"
		);
		exit(112);
	}
	*pppPos = argv + i;
	return argc - i;
}

/* ************************************************************************* */
int main(int argc, char** argv) 
{
	int nRet = 0;
	const char* pSource = NULL;
	const char* pInterval = NULL;
	const char* pBeg = NULL;
	const char* pEnd = NULL;
	DasIO* pOut = NULL;
	DasStream* pSdOut = NULL;
	DasDesc* pDsdf = NULL;
	DasPkt* pPdOut = NULL;
	
	const char* sRdr = NULL;
	FILE* pPipe = NULL;
	bool bReqInterval = false;
   
	/* Exit on errors, log info messages and above */
	daslib_init(argv[0], DASERRDISP_EXIT, DASLOG_INFO, NULL);

	char** aPos = NULL;
	int nPos = parseArgs(argc, argv, &aPos); /* May not return */
	const char* sDsdfFile = aPos[0];
	
	if( (pDsdf = new_DasDesc_dsdf( sDsdfFile )) == NULL) return 112;

	/* A das2 or das3 DSDF given here by mistake would run its reader and
	   read das2 or das3 bytes as das1 floats */
	const char* sOther = otherStreamType(pDsdf);
	if(sOther != NULL)
		return daserrf(112, "%s looks like a %s data source description, not das1",
			sDsdfFile, sOther);
	
	/* add extra requirements for Das1 dsdfs */
	if(!DasDesc_has(pDsdf, "form"))
		return daserrf(112, "Keyword 'form' missing from DSDF file %s", 
				            sDsdfFile);
	
	bReqInterval = requiresInterval(pDsdf);
	
	/* Ephemeris readers take an INTERVAL ahead of the times, as das2 servers
	   already send it for any reader that requires one */
	int iNext = 1;
	if(bReqInterval){
		if(nPos < 4)
			return daserrf(112, "%s is for an ephemeris reader, give INTERVAL "
				"BEGIN END, use -h for help", sDsdfFile);
		pInterval = aPos[iNext++];
	}
	pBeg = aPos[iNext++];
	pEnd = aPos[iNext++];
	
   pSource = sDsdfFile;
	if(strrchr(sDsdfFile, '/')) pSource = strrchr(sDsdfFile,'/') + 1;
	pOut = new_DasIO(pSource, new_DasXport_stdout(), NULL);
	pSdOut = new_DasStream();
	DasDesc_setProp( (DasDesc*)pSdOut, "Time", "start", pBeg );
	DasDesc_setProp( (DasDesc*)pSdOut, "Time", "end", pEnd );
	
	DasTime dt = {0};
	if(!DasTime_fromStr(&dt, pBeg))
		return daserrf(112, "[%s] ERROR: Couldn't parse %s as a date time", g_sMyName, pBeg);
	
   g_xBaseUs2000 = DasTime_toPoint(&dt, DASUNITS_US2000);

   if( (pPdOut = createPktDesc((DasDesc*)pSdOut, pDsdf, sDsdfFile)) == NULL)
		return 112;
	DasStream_addDesc(pSdOut, (DasDesc*)pPdOut, 1);
	 
	/* Add in stream properties from command line and DSDF */
	DasDesc_setProp((DasDesc*)pSdOut, "Time", "start", pBeg);
	DasDesc_setProp((DasDesc*)pSdOut, "Time", "end", pEnd);
	
	addStreamProps(pDsdf, pSdOut);
	 
	DasIO_writeStreamDesc(pOut, pSdOut);
	DasIO_writeDesc(pOut, (DasDesc*)pPdOut, 1);
	
	if( (sRdr = DasDesc_val(pDsdf,"reader")) == NULL)
		return daserrf(112, "Error in %s, 'reader' value not defined", sDsdfFile);
	
	pPipe = openReader(sRdr, pInterval, pBeg, pEnd, aPos + iNext, nPos - iNext);
	if(pPipe == NULL){
		daslog_errorf("Couldn't start the reader for %s", sDsdfFile);
		DasIO_exceptionf(pOut, DASEXCEPTTYPE_SERVER_ERR, 
			"The das1 reader for %s couldn't be started", pSource);
		return 112;
	}
	
	nRet = das1ToDas2(pPipe, pPdOut, pOut);
	int nStat = pclose(pPipe);
	if(nRet != DAS_OKAY) return nRet;  /* Output failed, nothing more can go out */

	/* The reader's own messages went to stderr, the stream only says it failed.
	   A server can't tell a reader that failed early from a quiet interval
	   unless the stream and the exit status both say so. */
	if(nStat != 0){
		char sWhy[64];
#ifdef _WIN32
		snprintf(sWhy, sizeof(sWhy), "exited with status %d", nStat);
#else
		if(nStat == -1)
			snprintf(sWhy, sizeof(sWhy), "could not be waited for");
		else if(WIFEXITED(nStat))
			snprintf(sWhy, sizeof(sWhy), "exited with status %d", WEXITSTATUS(nStat));
		else if(WIFSIGNALED(nStat))
			snprintf(sWhy, sizeof(sWhy), "was stopped by signal %d", WTERMSIG(nStat));
		else
			snprintf(sWhy, sizeof(sWhy), "ended abnormally");
#endif
		daslog_errorf("The das1 reader for %s %s", sDsdfFile, sWhy);
		DasIO_exceptionf(pOut, DASEXCEPTTYPE_SERVER_ERR, 
			"The das1 reader for %s %s", pSource, sWhy);
		return 112;
	}
	return DAS_OKAY;
}
