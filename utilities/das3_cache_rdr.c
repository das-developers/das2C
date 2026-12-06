/* das3_cache_rdr: join cache block files into one stream for a range.
 *
 * Contract: co_notes/feature_das3_cache_rdr.md and decision D1 in
 * dasflex/co_notes/design_cache_system.md.
 *
 * The front door principle: this program learns EVERYTHING from argv.
 * The server passes a rendered uri.h template with the norm-params,
 * format and resolution components baked in as literals, plus one range
 * per constrained coordinate.  No internal.json, flex.json or dsdf is
 * read here; level selection and miss detection are the server's job,
 * done before this program runs.  Request metadata is the server's too:
 * it arrives as -p properties, this program does not interpret them.
 *
 *   das3_cache_rdr [options] TEMPLATE time:BEG,END
 *
 * Compared to utilities/das2_cache_rdr.c, everything that read dsdf
 * cacheLevel lines, chose a bin and walked directories by hand is gone:
 * DasUriTplt_newList() replaces about four hundred lines of that.  The stream
 * merge callbacks are carried over nearly verbatim since the job is
 * unchanged: one stream out of many block files, repeated headers
 * dropped, packet IDs reconciled, records trimmed to the request range.
 *
 * Limits (all exit loudly, nothing is silent):
 *   - time coordinate only; --coord is reserved but refused
 *   - das2 stream blocks only (.d2s); das3 block merging needs the
 *     dataset-level API
 */

#define _POSIX_C_SOURCE 200112L

#include <stdio.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#ifdef _WIN32
#define PATH_MAX 260
#else
#include <limits.h>
#endif

#include <das3/core.h>

#define P_ERR 92
#define PROP_MAX 64

/* ************************************************************************* */
/* Caller supplied header properties, -p [TYPE:]NAME=VALUE                   */

typedef struct prop_arg {
	const char* sType;   /* library type name */
	uint32_t uMulti;     /* DASPROP_SINGLE, _RANGE or _SET */
	char cKind;          /* item kind: s(tring) b(ool) i(nteger) r(eal) t(ime) */
	char sName[64];
	char* sVal;          /* normalized value, owned */
	char cSep;           /* set separator, 0 for others */
	DasUnits units;
} prop_arg_t;

static const struct { const char* sType; uint32_t uMulti; char cKind; } g_propTypes[] = {
	{"string",        DASPROP_SINGLE, 's'}, {"bool",          DASPROP_SINGLE, 'b'},
	{"integer",       DASPROP_SINGLE, 'i'}, {"real",          DASPROP_SINGLE, 'r'},
	{"datetime",      DASPROP_SINGLE, 't'}, {"integerRange",  DASPROP_RANGE,  'i'},
	{"realRange",     DASPROP_RANGE,  'r'}, {"datetimeRange", DASPROP_RANGE,  't'},
	{"stringArray",   DASPROP_SET,    's'}, {"integerArray",  DASPROP_SET,    'i'},
	{"realArray",     DASPROP_SET,    'r'},
};

/* The library stores property values as given, so check each item here */
static bool _validItem(char cKind, const char* pBeg, size_t uLen)
{
	char sItem[128] = {'\0'};
	while((uLen > 0) && isspace((unsigned char)*pBeg)){ ++pBeg; --uLen; }
	while((uLen > 0) && isspace((unsigned char)pBeg[uLen-1])) --uLen;
	if(cKind == 's') return true;
	if((uLen == 0) || (uLen > 127)) return false;
	memcpy(sItem, pBeg, uLen);

	char* pEnd = NULL;
	DasTime dt;
	switch(cKind){
	case 'b':
		return (strcmp(sItem,"true") == 0)||(strcmp(sItem,"false") == 0)||
		       ((uLen == 1) && (strchr("tTfF01", sItem[0]) != NULL));
	case 'i': strtoll(sItem, &pEnd, 10); return (*pEnd == '\0');
	case 'r': strtod(sItem, &pEnd);      return (*pEnd == '\0');
	case 't': return DasTime_fromStr(&dt, sItem);
	}
	return false;
}

static bool _validItems(const prop_arg_t* pProp)
{
	const char* pVal = pProp->sVal;
	if(pProp->uMulti == DASPROP_RANGE){
		const char* pTo = strstr(pVal, " to ");
		return _validItem(pProp->cKind, pVal, pTo - pVal) &&
		       _validItem(pProp->cKind, pTo + 4, strlen(pTo + 4));
	}
	if(pProp->uMulti == DASPROP_SET){
		const char* pItem = pVal;
		const char* pEnd;
		while(*pItem != '\0'){
			if(pProp->cSep == ' '){
				while(isspace((unsigned char)*pItem)) ++pItem;
				if(*pItem == '\0') break;
				for(pEnd = pItem; (*pEnd != '\0') && !isspace((unsigned char)*pEnd); ++pEnd);
			}
			else
				for(pEnd = pItem; (*pEnd != '\0') && (*pEnd != pProp->cSep); ++pEnd);
			if(!_validItem(pProp->cKind, pItem, pEnd - pItem)) return false;
			pItem = (*pEnd == '\0') ? pEnd : pEnd + 1;
		}
		return true;
	}
	return _validItem(pProp->cKind, pVal, strlen(pVal));
}

/* Start of the last item of a range or list, so units can be split off it */
static char* _lastItem(char* sVal)
{
	char* pLast = sVal;
	const char* aSeps[] = {",", ";", " to "};
	for(int i = 0; i < 3; ++i){
		char* p = sVal;
		while((p = strstr(p, aSeps[i])) != NULL){
			p += strlen(aSeps[i]);
			if(p > pLast) pLast = p;
		}
	}
	return pLast;
}

/* Parse one -p argument.  The shell friendly forms are accepted here and
   rewritten into what the stream grammar allows: units run into the number
   (60s), a comma for " to " in ranges, commas between set items. */
static int _parseProp(const char* sArg, bool bDas2, prop_arg_t* pProp)
{
	memset(pProp, 0, sizeof(prop_arg_t));
	pProp->units = DASUNITS_DIMENSIONLESS;

	const char* pEq = strchr(sArg, '=');
	if(pEq == NULL)
		return daserrf(P_ERR, "Can't parse '-p %s', expected [TYPE:]NAME=VALUE", sArg);

	const char* pName = sArg;
	const char* pColon = memchr(sArg, ':', pEq - sArg);
	size_t uType = 0;
	if(pColon != NULL){
		size_t uLen = pColon - sArg;
		for(uType = 0; uType < sizeof(g_propTypes)/sizeof(g_propTypes[0]); ++uType){
			if((strlen(g_propTypes[uType].sType) == uLen)&&
				(strncmp(g_propTypes[uType].sType, sArg, uLen) == 0))
				break;
		}
		if(uType == sizeof(g_propTypes)/sizeof(g_propTypes[0]))
			return daserrf(P_ERR, "Unknown property type '%.*s' in '-p %s'",
				(int)uLen, sArg, sArg);
		pName = pColon + 1;
	}
	pProp->sType  = g_propTypes[uType].sType;
	pProp->uMulti = g_propTypes[uType].uMulti;
	pProp->cKind  = g_propTypes[uType].cKind;

	if((pEq - pName) < 1 || (pEq - pName) > 63)
		return daserrf(P_ERR, "Property name missing or too long in '-p %s'", sArg);
	strncpy(pProp->sName, pName, pEq - pName);

	/* Room for every comma turning into " to " */
	const char* sVal = pEq + 1;
	if((pProp->sVal = (char*)calloc(strlen(sVal)*4 + 1, 1)) == NULL)
		return daserr(P_ERR, "Out of memory");
	strcpy(pProp->sVal, sVal);
	char* pVal = pProp->sVal;

	if((pProp->cKind == 'i')||(pProp->cKind == 'r')){
		char* pNum = _lastItem(pVal);
		char* pEnd = NULL;
		strtod(pNum, &pEnd);
		if(pEnd == pNum)
			return daserrf(P_ERR, "No number at '%s' in '-p %s'", pNum, sArg);
		char sUnits[64] = {'\0'};
		const char* p = pEnd;
		while(*p == ' ') ++p;
		strncpy(sUnits, p, 63);
		*pEnd = '\0';
		if(sUnits[0] != '\0') pProp->units = DasUnits_fromStr(sUnits);
	}

	if((pProp->uMulti == DASPROP_RANGE) && (strstr(pVal, " to ") == NULL)){
		char* pComma = strchr(pVal, ',');
		if((pComma == NULL) || (strchr(pComma + 1, ',') != NULL))
			return daserrf(P_ERR, "A range needs two values, BEG,END or "
				"'BEG to END', in '-p %s'", sArg);
		memmove(pComma + 4, pComma + 1, strlen(pComma + 1) + 1);
		memcpy(pComma, " to ", 4);
	}

	/* das2 clients split arrays on commas.  For das3, ';' is a schema
	   terminator and passes through, commas are not, so they become the
	   default whitespace split unless an item has spaces. */
	if(pProp->uMulti == DASPROP_SET){
		if(bDas2){
			pProp->cSep = ',';
			for(char* p = pVal; *p != '\0'; ++p)
				if(*p == ';') *p = ',';
		}
		else if(strchr(pVal, ';') != NULL)
			pProp->cSep = ';';
		else{
			pProp->cSep = (strpbrk(pVal, " \t") == NULL) ? ' ' : ';';
			for(char* p = pVal; *p != '\0'; ++p)
				if(*p == ',') *p = pProp->cSep;
		}
	}

	/* das2 headers have no type for these, don't write one they'd misread */
	if(bDas2){
		bool bUnits = (pProp->units != DASUNITS_DIMENSIONLESS);
		if((strcmp(pProp->sType, "stringArray") == 0)||
			(strcmp(pProp->sType, "integerArray") == 0)||
			(strcmp(pProp->sType, "integerRange") == 0)||
			((strcmp(pProp->sType, "realRange") == 0) && !bUnits)||
			((strcmp(pProp->sType, "realArray") == 0) && bUnits))
			return daserrf(P_ERR, "The cache files are das2 (.d2s), and das2 "
				"headers have no type for '-p %s'.  They lack string and integer "
				"arrays, integer ranges, real ranges without units and real "
				"arrays with units.", sArg);
	}

	if(!_validItems(pProp))
		return daserrf(P_ERR, "'%s' is not a valid %s in '-p %s'", pProp->sVal,
			pProp->sType, sArg);

	/* Java clients only read the spelled out forms */
	if(pProp->cKind == 'b'){
		const char* p = pVal;
		while(isspace((unsigned char)*p)) ++p;
		strcpy(pVal, (strchr("tT1", *p) != NULL) ? "true" : "false");
	}
	return DAS_OKAY;
}

static int _setProps(DasDesc* pDesc, prop_arg_t* aProps, int nProps, int nStd)
{
	int nRet;
	for(int i = 0; i < nProps; ++i){
		nRet = DasDesc_flexSet(pDesc, aProps[i].sType, 0, aProps[i].sName,
			aProps[i].sVal, aProps[i].cSep, aProps[i].units, nStd);
		if(nRet != DAS_OKAY) return nRet;
	}
	return DAS_OKAY;
}

/* ************************************************************************* */
/* Stream merge state, carried over from das2_cache_rdr.c                   */

typedef struct handler_data {
	bool bHdrSent;
	int nPktsSent;
	double rBeg;        /* request begin, us2000, widen applied   */
	double rEnd;        /* request end, us2000, widen applied     */
	const char* sBeg;   /* request begin as given, for messages */
	const char* sEnd;
	DasIO* pOut;
	DasStream* pSdOut;
	DasBuf* pBuf;       /* re-encoded payloads, sized by onPktHdr */
	size_t uBufSz;
	prop_arg_t* aProps; /* from -p, override the block header's */
	int nProps;
	int nStd;           /* DASPROP_DAS2 or _DAS3 */
} handler_data_t;


das_errcode onStreamHdr(DasStream* pSdIn, void* vpHDat)
{
	handler_data_t* pHDat = (handler_data_t*)vpHDat;
	DasDesc* pSdOut = (DasDesc*)(pHDat->pSdOut);

	if(!pHDat->bHdrSent){
		DasDesc_copyIn(pSdOut, (DasDesc*)pSdIn);
		das_errcode nRet = _setProps(pSdOut, pHDat->aProps, pHDat->nProps, pHDat->nStd);
		if(nRet != 0) return nRet;

		nRet = DasIO_writeStreamDesc(pHDat->pOut, pHDat->pSdOut);
		if(nRet != 0) return nRet;
		pHDat->bHdrSent = true;
	}
	return 0;
}

das_errcode onPktHdr(DasStream* pSdIn, DasPkt* pPdIn, int nPktId, void* vpHDat)
{
	handler_data_t* pHDat = (handler_data_t*)vpHDat;
	DasStream* pSdOut = pHDat->pSdOut;
	DasPkt* pPdOut = NULL;

	/* Encoding writes exactly the wire size decoding just demanded */
	size_t uRecBytes = DasPkt_recBytes(pPdIn);
	if(uRecBytes > pHDat->uBufSz){
		if(pHDat->pBuf) del_DasBuf(pHDat->pBuf);
		if((pHDat->pBuf = new_DasBuf(uRecBytes)) == NULL) return P_ERR;
		pHDat->uBufSz = uRecBytes;
	}

	if((pPdOut = DasStream_pkt(pSdOut, nPktId)) != NULL){
		/* Drop repeated packet descriptions, re-emit true redefinitions */
		if(DasPkt_isSameFmt(pPdIn, pPdOut))
			return 0;
		DasStream_freeDesc(pSdOut, (DasDesc*)pPdOut);
	}

	if((pPdOut = DasStream_clonePkt(pSdOut, pSdIn, nPktId)) == NULL)
		return P_ERR;

	return DasIO_writeDesc(pHDat->pOut, (DasDesc*)pPdOut, nPktId);
}

das_errcode onPktData(DasPkt* pPktIn, int nPktId, void* vpHDat)
{
	handler_data_t* pHDat = (handler_data_t*)vpHDat;

	/* Trim to the (widened) request range.  Only the first and last
	   block can straddle it, but the per-packet test keeps the logic
	   one screen long; see the RawDataHandler note in das2_cache_rdr.c
	   for the pass-through upgrade both programs want. */
	DasPlane* pPlane = DasPkt_xPlane(pPktIn);
	double rX = DasPlane_valAt(pPlane, 0);
	if(strcmp(DasPlane_units(pPlane), DASUNITS_US2000) != 0)
		rX = DasUnits_convert(rX, DasPlane_units(pPlane), DASUNITS_US2000);
	if(rX < pHDat->rBeg) return 0;
	if(rX >= pHDat->rEnd) return 0;

	das_errcode nRet = DAS_OKAY;
	DasBuf_reset(pHDat->pBuf);
	if((nRet = DasPkt_encodeData(pPktIn, pHDat->pBuf)) != DAS_OKAY)
		return nRet;

	size_t uLen = 0;
	const uint8_t* pData = DasBuf_data(pHDat->pBuf, &uLen);
	nRet = DasIO_writePktBytes(pHDat->pOut, nPktId, pData, uLen);
	if(nRet == 0){
		pHDat->nPktsSent += 1;
		return 0;
	}
	return nRet;
}

/* Exceptions inside block files (typically no-data notes from the build
   pipeline) must not end the merge; we count packets and write our own
   no-data message if nothing came through. */
#ifdef __GNUC__
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#endif
das_errcode onIgnoreExcept(DasStream* pSd, const DasExcept* pExcept, void* vpHDat)
{
	return DAS_OKAY;
}
#ifdef __GNUC__
#pragma GCC diagnostic pop
#endif

void sendNoData(handler_data_t* pHDat)
{
	if(!pHDat->bHdrSent)
		DasIO_writeStreamDesc(pHDat->pOut, pHDat->pSdOut);

	char sMsg[512] = {'\0'};
	snprintf(sMsg, 511, "No data in the interval %s to %s in this cache set",
	         pHDat->sBeg, pHDat->sEnd);

	daserr_setDisp(DASERRDISP_RET);
	DasExcept* pEx = new_DasExcept(DASEXCEPTTYPE_NO_DATA, sMsg);
	daserr_setDisp(DASERRDISP_EXIT);

	DasIO_exception(pHDat->pOut, pEx);
	del_DasExcept(pEx);
}

/* ************************************************************************* */

void prnHelp(void)
{
	printf(
"SYNOPSIS\n"
"   das3_cache_rdr - Read a time range from a das stream cache\n"
"\n"
"USAGE\n"
"   das3_cache_rdr [options] TEMPLATE RANGE\n"
"\n"
"DESCRIPTION\n"
"   A das stream cache is a directory tree of pre-computed data files, one\n"
"   file for each fixed block of time (an hour, a day, a month, ...), so that\n"
"   a server can answer requests without re-running the original data\n"
"   reader.  das3_cache_rdr finds the cache files that overlap the time range\n"
"   BEG to END, joins them into a single das stream, drops any records outside\n"
"   the range and writes the result to standard output.\n"
"\n"
"   Records are kept or dropped whole, they are not cut.  A record is kept\n"
"   when its time tag falls in the range: at or after BEG and before END.\n"
"   The time tag is the record's reference time when it has one, as with\n"
"   waveforms and other records of time offsets, otherwise its center time.\n"
"   So a record that starts inside the range is kept even if it runs past\n"
"   END, and a record that starts before BEG is dropped even if it runs into\n"
"   the range.  Use -w to pick up records that start earlier.\n"
"\n"
"   A dasFlex server runs this program instead of the initial das reader when\n"
"   a request can be served from it read cache.  Run it manually to check that\n"
"   a cache holds what you expect, or to pull data from the cache directly.\n"
"   Das3_cache_rdr only reads cache files, it doesn't create, update or delete\n"
"   It also has no configuration files, everything it needed to service read\n"
"   request is provided in program arguments.\n"
"\n"
"ARGUMENTS\n"
"   TEMPLATE  The path pattern for the cache files of one dataset at one\n"
"             resolution.  Time fields in the path are written as $ codes,\n"
"             which are filled in for each block in the range:\n"
"\n"
"                $Y  year, four digits      $H  hour, 00-23\n"
"                $m  month, 01-12           $M  minute, 00-59\n"
"                $d  day of month, 01-31    $S  second, 00-59\n"
"\n"
"             Put TEMPLATE in single quotes so that the shell does not try to\n"
"             expand the $ codes.  For a cache of daily files:\n"
"\n"
"                '/data/cache/cassini/rpws/survey/$Y/$m/$Y-$m-$d.d2s'\n"
"\n"
"             The file extension gives the stream format: .d2s for das2\n"
"             streams, .d3b for das3 streams.  All the files matched by one\n"
"             TEMPLATE must be in the same format.\n"
"\n"
"   RANGE     The range to output, written COORD:BEG,END.  COORD names the\n"
"             coordinate the cache is organized by; only \"time\" is\n"
"             supported.  Records at BEG are included, records at END are\n"
"             not.  BEG and END may be in most common date-time forms, for\n"
"             example 2013-05-08, 2013-05-08T12:30 or \"2013-05-08 12:30:00\":\n"
"\n"
"                time:2013-05-08,2013-05-09\n"
"\n"
"             Quote a RANGE that contains spaces.\n"
"\n"
"OPTIONS\n"
"   -w SEC, --widen=SEC\n"
"             Widen the range by SEC seconds on each side.  Use it so that\n"
"             plots reach the data points just past their edges, or so that a\n"
"             very short range still returns a point.  If the widened range\n"
"             reaches into a neighboring block, that file is read too.\n"
"\n"
"   -p [TYPE:]NAME=VALUE, --prop=[TYPE:]NAME=VALUE\n"
"             Add a property to the output stream header, replacing any\n"
"             property of the same name already there.  May be given more\n"
"             than once.  TYPE is one of string (the default), bool,\n"
"             integer, real, datetime, integerRange, realRange,\n"
"             datetimeRange, stringArray, integerArray or realArray.\n"
"             Units follow a number, with or without a space.  A range may\n"
"             be written with a comma in place of \" to \", and array items\n"
"             may be separated by commas, which avoids quoting in scripts:\n"
"\n"
"                -p cacheTag=HFRL\n"
"                -p real:cacheRes=60s\n"
"                -p datetimeRange:cacheRange=2014-01-10,2015-01-01\n"
"                -p stringArray:bands=LFRL,LFRH,HFRL,HFRH\n"
"\n"
"             Separate array items with ';' instead when an item contains a\n"
"             comma.  das2 streams have no string or integer arrays, so\n"
"             those types are refused when TEMPLATE names .d2s files.  A\n"
"             VALUE that does not parse as TYPE is an error.\n"
"\n"
"   --coord DEF\n"
"             Reserved for caches organized by something other than time.\n"
"             Not available in this version.\n"
"\n"
"   -h, --help\n"
"             Show this help text and exit.\n"
"\n"
"OUTPUT\n"
"   The das stream goes to standard output, progress and error messages go to\n"
"   standard error.  The stream header is taken from the first cache file\n"
"   read.  das3_cache_rdr adds nothing to it except the properties given\n"
"   with -p.\n"
"\n"
"   If no records fall inside the range, including when no cache files match\n"
"   at all, the output is a valid stream that ends with a \"no data in\n"
"   interval\" message.  That is a normal result, not an error.\n"
"\n"
"EXIT STATUS\n"
"   0 on success, including when the range held no data.  Nonzero for a bad\n"
"   command line, or for a cache file that can't be read or is not a valid\n"
"   das stream.\n"
"\n"
"LIMITATIONS\n"
"   Missing cache files are not reported.  Only the files that exist are\n"
"   read, so a missing block shows up as a gap in the output.  The dasFlex\n"
"   server checks that the blocks it needs exist before it runs this program.\n"
"\n"
"EXAMPLES\n"
"   Print one day of data from a daily das2 cache as text:\n"
"\n"
"      das3_cache_rdr '/data/cache/cassini/rpws/survey/$Y/$m/$Y-$m-$d.d2s' \\\n"
"         time:2013-05-08,2013-05-09 | das2_ascii\n"
"\n"
"   Read one day of 60 second averages, labeled the way a dasFlex server\n"
"   would label them, and print it as text:\n"
"\n"
"      das3_cache_rdr -p cacheTag=HFRL -p real:cacheRes=60s \\\n"
"         '/cache/data/cassini/rpws/survey/HFRL/$Y/$m/$Y-$m-$d_bin-60s.d2s' \\\n"
"         time:2013-05-08,2013-05-09 | das2_ascii\n"
"\n"
"MAINTAINER\n"
"   Chris Piker <chris-piker@uiowa.edu>\n"
"\n"
"SEE ALSO\n"
"   das3_text        Print a das stream as text\n"
"   das3_csv         Convert a das stream to CSV\n"
"   das2_cache_rdr   Legacy cache reader for das2py-servers\n"
"   https://das2.org\n"
"\n");
}

/* ************************************************************************* */

int main(int argc, char* argv[])
{
	double rWiden = 0.0;
	const char* sTplt = NULL;
	const char* sRange = NULL;
	char sBeg[64] = {'\0'};
	char sEnd[64] = {'\0'};
	const char* aPropArgs[PROP_MAX];
	int nProps = 0;

	daslib_init(argv[0], DASERRDISP_EXIT, DASLOG_INFO, NULL);

	for(int i = 1; i < argc; i++){
		if((strcmp(argv[i],"-h")==0)||(strcmp(argv[i],"--help")==0)){
			prnHelp();
			return 0;
		}
		if(strcmp(argv[i], "--coord") == 0){
			return daserrf(P_ERR,
				"--coord is reserved for caches organized by something other "
				"than time and is not implemented yet");
		}
		const char* sWiden = NULL;
		if(strcmp(argv[i], "-w") == 0){
			if(argc <= i+1)
				return daserrf(P_ERR, "Argument missing for widen (-w)");
			sWiden = argv[++i];
		}
		else if(strncmp(argv[i], "--widen=", 8) == 0)
			sWiden = argv[i] + 8;
		if(sWiden != NULL){
			if(!dasstr_toDouble(sWiden, &rWiden) || (rWiden < 0.0))
				return daserrf(P_ERR, "Bad widen value '%s'", sWiden);
			continue;
		}
		const char* sProp = NULL;
		if(strcmp(argv[i], "-p") == 0){
			if(argc <= i+1)
				return daserrf(P_ERR, "Argument missing for property (-p)");
			sProp = argv[++i];
		}
		else if(strncmp(argv[i], "--prop=", 7) == 0)
			sProp = argv[i] + 7;
		if(sProp != NULL){
			if(nProps == PROP_MAX)
				return daserrf(P_ERR, "More than %d properties given", PROP_MAX);
			aPropArgs[nProps++] = sProp;
			continue;
		}
		if(argv[i][0] == '-')
			return daserrf(P_ERR, "Unknown option '%s'", argv[i]);
		if(sTplt == NULL)
			sTplt = argv[i];
		else if(sRange == NULL)
			sRange = argv[i];
		else
			return daserrf(P_ERR, "Ranges over more than one coordinate are "
				"not implemented yet, at '%s'", argv[i]);
	}

	if((sTplt == NULL) || (sRange == NULL)){
		fprintf(stderr, "Usage: das3_cache_rdr [options] TEMPLATE RANGE\n"
		        "Issue %s -h for details.\n", argv[0]);
		return 13;
	}

	/* COORD splits at the first colon, so times may hold colons */
	char sCoord[32] = {'\0'};
	int nUsed = 0;
	if((sscanf(sRange, "%31[^:]:%63[^,],%63[^,]%n", sCoord, sBeg, sEnd, &nUsed) != 3)
		|| (sRange[nUsed] != '\0'))
		return daserrf(P_ERR,
			"Can't parse range '%s', expected COORD:BEG,END", sRange);
	if(strcmp(sCoord, "time") != 0)
		return daserrf(P_ERR,
			"Coordinate '%s' is not implemented, only time (see --coord)", sCoord);

	size_t uLen = strlen(sTplt);
	if((uLen > 4) && (strcmp(sTplt + uLen - 4, ".d3b") == 0))
		return daserrf(P_ERR, "das3 block merging is not implemented yet");
	bool bDas2 = true;

	/* Parse all properties before anything is written */
	prop_arg_t aProps[PROP_MAX];
	for(int i = 0; i < nProps; ++i)
		if(_parseProp(aPropArgs[i], bDas2, aProps + i) != DAS_OKAY)
			return P_ERR;

	/* The record trim bounds, widen applied */
	DasTime dtBeg = {0}, dtEnd = {0};
	if(!DasTime_fromStr(&dtBeg, sBeg))
		return daserrf(P_ERR, "Can't parse begin time '%s'", sBeg);
	if(!DasTime_fromStr(&dtEnd, sEnd))
		return daserrf(P_ERR, "Can't parse end time '%s'", sEnd);

	double rBeg = DasTime_toPoint(&dtBeg, DASUNITS_US2000) - rWiden*1.0e+6;
	double rEnd = DasTime_toPoint(&dtEnd, DASUNITS_US2000) + rWiden*1.0e+6;
	if(rEnd <= rBeg)
		return daserrf(P_ERR, "Begin %s is not before end %s", sBeg, sEnd);

	/* The file selection bounds: the widened range, so widening that reaches
	   into the neighbor block picks that block up too */
	DasTime dtSelBeg = {0}, dtSelEnd = {0};
	DasTime_fromPoint(&dtSelBeg, rBeg, DASUNITS_US2000);
	DasTime_fromPoint(&dtSelEnd, rEnd, DASUNITS_US2000);
	char sSelBeg[64] = {'\0'}, sSelEnd[64] = {'\0'};
	DasTime_toIsoC(&dtSelBeg, 0, sSelBeg, 63);
	DasTime_toIsoC(&dtSelEnd, 0, sSelEnd, 63);

	DasRng rng;
	if(DasRng_fromIso(&rng, sSelBeg, sSelEnd) != DAS_OKAY)
		return daserrf(P_ERR, "Can't form a time range from %s to %s",
		                 sSelBeg, sSelEnd);
	DasDimRng dr;
	DasDimRng_set(&dr, "time", &rng);

	size_t uFiles = 0;
	char** ppFiles = DasUriTplt_newList(sTplt, DasUriSegDef_timeToks(), 1, &dr, &uFiles);

	/* Merge whatever matched into one output stream */
	handler_data_t hdat = {0};
	hdat.rBeg = rBeg;
	hdat.rEnd = rEnd;
	hdat.sBeg = sBeg;
	hdat.sEnd = sEnd;
	hdat.pOut = new_DasIO("das3_cache_rdr", new_DasXport_stdout(), NULL);
	hdat.pSdOut = new_DasStream();
	hdat.aProps = aProps;
	hdat.nProps = nProps;
	hdat.nStd = bDas2 ? DASPROP_DAS2 : DASPROP_DAS3;

	/* Also the header of the no-data reply, and a check of every value */
	if(_setProps((DasDesc*)hdat.pSdOut, aProps, nProps, hdat.nStd) != DAS_OKAY)
		return P_ERR;

	if((ppFiles == NULL) || (uFiles == 0)){
		daslog_infof("0 cache blocks match %s", sTplt);
		sendNoData(&hdat);
		DasIO_close(hdat.pOut);
		return 0;
	}

	DasIOProc proc;
	init_DasIOProc(&proc, &hdat);
	proc.onStream = onStreamHdr;
	proc.onPkt = onPktHdr;
	proc.onPktData = onPktData;
	proc.onClose = onIgnoreExcept;

	int nRet = 0;
	DasIO* pIn = NULL;
	for(size_t u = 0; u < uFiles; u++){
		if(pIn != NULL){ del_DasIO(pIn); pIn = NULL; }

		daslog_infof("Reading: %s", ppFiles[u]);
		pIn = new_DasIO("das3_cache_rdr",
		                new_DasXport_file(ppFiles[u], "r"), NULL);
		if(pIn == NULL)
			continue;

		DasIO_addProc(pIn, &proc);
		if((nRet = DasIO_readAll(pIn)) != 0) break;
	}
	if(pIn != NULL) del_DasIO(pIn);
	free(ppFiles);

	if((nRet == 0) && (hdat.nPktsSent == 0))
		sendNoData(&hdat);

	DasIO_close(hdat.pOut);
	if(hdat.pBuf) del_DasBuf(hdat.pBuf);

	daslog_infof("%d packets sent from %zu cache block(s)",
	              hdat.nPktsSent, uFiles);
	return nRet;
}
