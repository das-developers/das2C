/* Copyright (C) 2015-2019 Chris Piker <chris-piker@uiowa.edu>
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

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <stdbool.h>
#include <math.h>

#include "util.h"
#include "dsdf.h"
#include "desc_p.h"  /* turns on loose property parsing */

/* DSDF lines follow IDL syntax, a '$' continues one onto the next.  IDL 8.3
   has a 2250 character line limit, the value below holds 10 of those. */
#define IDL_STR_BUF_LIMIT 22500


/*****************************************************************************/
/* DSDF Parsing */

static void _removeComments(char* line)
{
	int i;
	char quoteChar = 0;
	char cc;
	int cont;

	i = 0;
	cont = 1;
	while (cont && i < strlen(line)) {
		cc = line[i];
		if (quoteChar) {
			if (cc == quoteChar) {
				quoteChar = 0;
			}
		} else {
			if (cc == '\'' || cc == '\"') {
				quoteChar = cc;
			} else if (cc == ';') {
				line[i] = '\0';
				cont = 0;
			}
		}
		i++;
	}
}

static char* _stringTrim( char * string ) {
    int i;
    int isWhiteSpace;
    int cont;
    char cc;
    char * result=NULL;

    /* find first non-whitespace char */
    i=0;
    cont=1;
    while( cont && i<strlen(string)-1 ) {
        cc= string[i];
        isWhiteSpace= ( cc==' ' || cc=='\t' );
        if ( !isWhiteSpace ) {
            result= string+i;
            cont= 0;
        } else {
            i++;
        }
    }

    /* find last non-whitespace char */
    i= strlen( string ) -1;
    cont= 1;
    while ( cont && i>=0 ) {
        cc= string[i];
        isWhiteSpace= ( cc==' ' || cc=='\t' || cc=='\n' );
        if ( !isWhiteSpace ) {
            string[i+1]=0;
            cont=0;
        } else {
            i--;
        }
    }
    return result;
}

static char* _stringUnquote(char * sVal)
{
	char quoteChar;
	quoteChar = sVal[0];
	if (quoteChar != '\'' && quoteChar != '"') {
		daserrf(23, "DSDF string to be unquoted doesn't appear to be "
				"quoted: %s\n", sVal);
		return NULL;
	}

	if( sVal[ strlen(sVal) - 1 ] != quoteChar) {
		daserrf(23, "DSDF string missing closing quote: %s\n", sVal);
		return NULL;
	}
	sVal[ strlen(sVal) - 1 ] = '\0';

	return sVal + 1;
}


/* ************************************************************************* */
/* Main Parser Function */

DasDesc* new_DasDesc_dsdf(const char* sFileName)
{
	char sLine[IDL_STR_BUF_LIMIT] = {'\0'}; 
	
	size_t uLine = 0;
	char* pWrite = NULL;
	size_t uRead = 0;
	size_t uSpace = 22500;
	
	char* pEquals;
	char* sKey;
	char* sVal;
	FILE* pFile;
	DasDesc* pDsdf = NULL;

	if( (pFile = fopen( sFileName, "r" )) == NULL){
		daserrf(23, "Error opening %s", sFileName);
		return NULL;
	}
	 
	pDsdf = new_DasDesc();
	pDsdf->bLooseParsing = true;  /* The only place I know of that uses this. -cwp */
	bool bDone = false;
	while(!bDone){
		
		/* Handle IDL continuation character, which is a '$' */
		pWrite = sLine;
		uRead = 0;
		uSpace = IDL_STR_BUF_LIMIT;
		while(uSpace > 2){
			if(fgets(pWrite, uSpace, pFile) == NULL){
				*pWrite = '\0';  /* at EOF fgets leaves the buffer as it was */
				bDone = true;
				break;
			}
			uLine += 1;
			uRead = strlen(pWrite);
			uSpace -= uRead;
			
			if(uRead == 0){
				bDone = true;
				break;
			}
			
			/* if continued */
			pWrite += uRead - 1;
			
			/* if Continuation line */
			if(uRead == 1) break;
			if((uRead > 1) && (*(pWrite - 1) != '$')) break;
			
			pWrite -= 1;
			*pWrite = '\0';
			uSpace += 1;
		}
		
		_removeComments(sLine);
		
		/* split at =, should be no more continuation lines at this point, lines
		 * with no = are ignored */
		if( (pEquals = strchr( sLine, '=' )) !=NULL ){ 
			*pEquals = '\0';
			
			sKey = _stringTrim(sLine);
			sVal = _stringTrim(pEquals+1);
			
			if(sVal[0] == '\'' || sVal[0] == '\"' ){       
				sVal = _stringUnquote(sVal);
			}
			DasDesc_setProp(pDsdf, "String", sKey, sVal );
		}
		else{
			size_t uLen = strlen(sLine); 
			for(size_t u = 0; u<uLen; u++){
				if( ! isspace(sLine[u]) ){
					daserrf(23, "Syntax error in %s at line %zu", sFileName, uLine);
					return NULL;
				}
			}
		}

		memset(sLine, '\0', IDL_STR_BUF_LIMIT - uSpace);
    }
   fclose( pFile );
	
	return pDsdf;
}

/* ************************************************************************* */
/* Parsing DSDF values */

/* Das1 DSDFs often give y_coordinate as IDL code, which the das1 servers
   ran through IDL.  The ones known (Cassini RPWS, 2001) are all arithmetic
   on findgen(), so they are evaluated here instead:

      findgen(1025) / (2048.0 * 140.e-3)
      [ 3.6 * ( (4.5^(1.0/32))^(0.5 + findgen(96)) ) ]

   Grammar, with IDL's precedence: ^ binds tightest, then * and /, then + and
   -, and unary minus applies after ^ (-2^2 is -4).  ^ groups right to left,
   which no known DSDF depends on.

      expr    = term {("+"|"-") term}
      term    = unary {("*"|"/") unary}
      unary   = ("-"|"+") unary | power
      power   = primary ["^" unary]
      primary = NUMBER | "findgen" "(" expr ")" | "(" expr ")" | "[" expr "]"

   The arithmetic is single precision, as IDL's findgen() is, so the values
   match what the das1 servers sent.  An operation between two arrays needs
   them to be the same length.  More functions can be added to primary as
   DSDFs that use them turn up. */

#define _EV_FINDGEN_MAX 1048576  /* sanity limit on findgen(N) */
#define _EV_DEPTH_MAX   64       /* nested ( and [, keeps the recursion shallow */

typedef struct dsdf_ev_val {
	float  fScalar;  /* the value when pArr is NULL */
	float* pArr;     /* else uLen values, owned */
	size_t uLen;
} _EvVal;

typedef struct dsdf_ev {
	const char* sExpr;  /* whole expression, for messages */
	const char* p;      /* read point */
	int nDepth;
	bool bErr;
} _Ev;

static _EvVal _ev_expr(_Ev* pEv);
static _EvVal _ev_unary(_Ev* pEv);

static void _ev_skip(_Ev* pEv)
{
	while(isspace((unsigned char)*(pEv->p))) ++(pEv->p);
}

static void _ev_free(_EvVal* pVal)
{
	free(pVal->pArr);
	pVal->pArr = NULL;
}

/* Reports the first error only, later calls just unwind */
static _EvVal _ev_fail(_Ev* pEv, const char* sWhy)
{
	if(!pEv->bErr)
		daserrf(23, "In y_coordinate '%.60s%s': %s %s%.20s%s", pEv->sExpr,
			(strlen(pEv->sExpr) > 60) ? "..." : "", sWhy,
			(*(pEv->p) == '\0') ? "at the end" : "at '", pEv->p,
			(*(pEv->p) == '\0') ? "" : "'");
	pEv->bErr = true;
	_EvVal val = {0.0f, NULL, 0};
	return val;
}

/* IDL names are not case sensitive */
static bool _ev_word(_Ev* pEv, const char* sWord)
{
	size_t u = 0;
	for(; sWord[u] != '\0'; ++u)
		if(tolower((unsigned char)pEv->p[u]) != sWord[u]) return false;
	if(isalnum((unsigned char)pEv->p[u]) || (pEv->p[u] == '_')) return false;
	pEv->p += u;
	return true;
}

/* Combine a and b element-wise, a scalar pairs with every element of an
   array.  Both are consumed, the result reuses an array operand's storage. */
static _EvVal _ev_binop(_Ev* pEv, char cOp, _EvVal a, _EvVal b)
{
	if((a.pArr != NULL) && (b.pArr != NULL) && (a.uLen != b.uLen)){
		_ev_free(&a);
		_ev_free(&b);
		return _ev_fail(pEv, "arrays of different lengths");
	}
	_EvVal r = (a.pArr != NULL) ? a : b;
	size_t uLen = (r.pArr != NULL) ? r.uLen : 1;
	for(size_t u = 0; u < uLen; ++u){
		float x = (a.pArr != NULL) ? a.pArr[u] : a.fScalar;
		float y = (b.pArr != NULL) ? b.pArr[u] : b.fScalar;
		float z;
		switch(cOp){
		case '+': z = x + y; break;
		case '-': z = x - y; break;
		case '*': z = x * y; break;
		case '/': z = x / y; break;
		default:  z = powf(x, y); break;
		}
		if(r.pArr != NULL) r.pArr[u] = z;
		else r.fScalar = z;
	}
	if((a.pArr != NULL) && (b.pArr != NULL)) free(b.pArr);  /* r holds a's */
	return r;
}

/* The part between ( and ), or [ and ] */
static _EvVal _ev_group(_Ev* pEv, char cClose)
{
	if(++(pEv->nDepth) > _EV_DEPTH_MAX) return _ev_fail(pEv, "nested too deeply");
	_EvVal val = _ev_expr(pEv);
	--(pEv->nDepth);
	if(pEv->bErr) return val;
	_ev_skip(pEv);
	if(*(pEv->p) != cClose){
		_ev_free(&val);
		return _ev_fail(pEv, (cClose == ')') ? "expected ')'" : "expected ']'");
	}
	++(pEv->p);
	return val;
}

static _EvVal _ev_primary(_Ev* pEv)
{
	_EvVal val = {0.0f, NULL, 0};
	_ev_skip(pEv);
	char c = *(pEv->p);

	if(c == '('){ ++(pEv->p); return _ev_group(pEv, ')'); }
	if(c == '['){ ++(pEv->p); return _ev_group(pEv, ']'); }

	if(_ev_word(pEv, "findgen")){
		_ev_skip(pEv);
		if(*(pEv->p) != '(') return _ev_fail(pEv, "expected '(' after findgen");
		++(pEv->p);
		_EvVal n = _ev_group(pEv, ')');
		if(pEv->bErr) return n;
		if(n.pArr != NULL){
			_ev_free(&n);
			return _ev_fail(pEv, "findgen() takes a single number");
		}
		if(!(n.fScalar >= 1.0f) || (n.fScalar > _EV_FINDGEN_MAX))
			return _ev_fail(pEv, "findgen() length out of range");
		val.uLen = (size_t)n.fScalar;  /* IDL truncates a fraction too */
		if((val.pArr = (float*)malloc(val.uLen * sizeof(float))) == NULL)
			return _ev_fail(pEv, "out of memory");
		for(size_t u = 0; u < val.uLen; ++u) val.pArr[u] = (float)u;
		return val;
	}

	if(isdigit((unsigned char)c) || (c == '.')){
		char* pEnd = NULL;
		val.fScalar = strtof(pEv->p, &pEnd);
		if(pEnd == pEv->p) return _ev_fail(pEv, "expected a number");
		pEv->p = pEnd;
		return val;
	}

	return _ev_fail(pEv, "expected a number, findgen(), '(' or '['");
}

static _EvVal _ev_power(_Ev* pEv)
{
	_EvVal a = _ev_primary(pEv);
	if(pEv->bErr) return a;
	_ev_skip(pEv);
	if(*(pEv->p) != '^') return a;
	++(pEv->p);
	_EvVal b = _ev_unary(pEv);
	if(pEv->bErr){ _ev_free(&a); return b; }
	return _ev_binop(pEv, '^', a, b);
}

static _EvVal _ev_unary(_Ev* pEv)
{
	_ev_skip(pEv);
	char c = *(pEv->p);
	if((c == '-') || (c == '+')){
		++(pEv->p);
		_EvVal val = _ev_unary(pEv);
		if(pEv->bErr || (c == '+')) return val;
		_EvVal neg = {-1.0f, NULL, 0};
		return _ev_binop(pEv, '*', neg, val);
	}
	return _ev_power(pEv);
}

static _EvVal _ev_term(_Ev* pEv)
{
	_EvVal a = _ev_unary(pEv);
	while(!pEv->bErr){
		_ev_skip(pEv);
		char c = *(pEv->p);
		if((c != '*') && (c != '/')) break;
		++(pEv->p);
		_EvVal b = _ev_unary(pEv);
		if(pEv->bErr){ _ev_free(&a); return b; }
		a = _ev_binop(pEv, c, a, b);
	}
	return a;
}

static _EvVal _ev_expr(_Ev* pEv)
{
	_EvVal a = _ev_term(pEv);
	while(!pEv->bErr){
		_ev_skip(pEv);
		char c = *(pEv->p);
		if((c != '+') && (c != '-')) break;
		++(pEv->p);
		_EvVal b = _ev_term(pEv);
		if(pEv->bErr){ _ev_free(&a); return b; }
		a = _ev_binop(pEv, c, a, b);
	}
	return a;
}

static double* _dsdf_evalArray(const char* sExpr, size_t* pLen)
{
	*pLen = 0;
	_Ev ev = {sExpr, sExpr, 0, false};
	_EvVal val = _ev_expr(&ev);
	if(!ev.bErr){
		_ev_skip(&ev);
		if(*(ev.p) != '\0'){
			_ev_free(&val);
			_ev_fail(&ev, "unexpected text");
		}
	}
	if(ev.bErr) return NULL;

	size_t uLen = (val.pArr != NULL) ? val.uLen : 1;
	double* pOut = (double*)calloc(uLen, sizeof(double));
	if(pOut == NULL){
		_ev_free(&val);
		daserrf(23, "Couldn't allocate an array of %zu doubles", uLen);
		return NULL;
	}
	for(size_t u = 0; u < uLen; ++u)
		pOut[u] = (val.pArr != NULL) ? val.pArr[u] : val.fScalar;
	_ev_free(&val);
	*pLen = uLen;
	return pOut;
}

/* ************************************************************************* */
/* Parse Text String into a double array, a das1 IDL expression if need be */

double* dasdsdf_newDoubles(const char* sArray, size_t* pLen) 
{
	*pLen = 0;  /* Documented as out-only, but the count below increments it */
	size_t uStrLen = strlen(sArray);
	bool bIsArray = false; 
	size_t u = 0;
	char c = '\0';
	bool bInNum = false;
	double* pVals = NULL;
	const char* p = NULL;
	double* pWrite = NULL;
	
	/* (1) See if this is an array and (2) get it's length */
	bIsArray = true;
	for(u = 0; u < uStrLen; u++) {
		c = sArray[u];
		
		if(isdigit(c) || c == 'E' || c == 'e' || c == '+' || c == '-' || c == '.'){
			if(!bInNum) *pLen = *pLen + 1;
			bInNum = true;
		}
		else{
			bInNum = false;
			/* Check for only other legal things I know how to deal with */
			if( ! (isspace(c) || c == ',' || c == '[' || c == ']') ){
				bIsArray = false;
				break;
			}
		}
	}
	
	/* Not a plain list of numbers, das1 DSDFs give some arrays as IDL code */
	if(!bIsArray)
		return _dsdf_evalArray(sArray, pLen);
	
	/* Okay, it's up to me now */
	if(*pLen == 0){
		daserrf(23, "Array has no members");
		return NULL;
	}

	if ((pVals = (double*) calloc(*pLen, sizeof (double))) == NULL) {
		daserrf(23, "Couldn't allocate an array of %zu doubles", *pLen);
		return NULL;
	}
	
	bInNum = false;
	pWrite = pVals;
	for(p = sArray; *p != '\0'; p++){
		c = *p;
		
		if(isdigit(c) || c == 'E' || c == 'e' || c == '+' || c == '-' || c == '.'){
			if(!bInNum){
				/* Only number characters, but not a list of numbers, "1 + 2"
				   for example */
				if( sscanf(p, "%lf", pWrite) != 1){
					free(pVals);
					return _dsdf_evalArray(sArray, pLen);
				}
				pWrite++;
			}
			bInNum = true;
		}
		else{
			bInNum = false;
		}
	}
	
	return pVals;
}

static bool _allSpace(const char* str){
	while(*str != '\0'){
		if(!isspace(*str)) return false;
		str++;
	}
	return true;
}

/* Straight outta the man page... */
static int _cmpstringp(const void *p1, const void *p2)
{
	/* The actual arguments to this function are "pointers to pointers to 
	   char", but strcmp(3) arguments are "pointers to char", hence the
		following cast plus dereference */

	return strcmp(* (char * const *) p1, * (char * const *) p2);
}

char* dasdsdf_normParam(
	const char* sRawParam, char* sNormParam, size_t uNormLen
){
	int nLen = strlen(sRawParam);
	char* sBuf = (char*)calloc(nLen + 1, sizeof(char));
	memcpy(sBuf, sRawParam, nLen+1);
	
	if((uNormLen < 9)||(uNormLen < strlen(sRawParam))) {
		daserrf(23, "Output buffer sNormParam is too small");
		return NULL;
	}
	
	memset(sNormParam, '\0', uNormLen);
	
	if( sNormParam == NULL || uNormLen < 1){
		daserrf(23, "Bad input arguments in dasdsdf_normParam");
		return NULL;
	}
	
	if((sRawParam == NULL) || _allSpace(sRawParam)){
		strncpy(sNormParam, "_noparam", uNormLen-1);
		return sNormParam;
	}
	
	/* Count the tokens */
	bool bInWord = false;
	int i = 0, nTok = 0;
	for(i = 0; i<nLen; i++){
		if(bInWord){
			if(isspace(sBuf[i]))
				bInWord = false;
		}
		else{
			if(!isspace(sBuf[i])){
				bInWord = true;
				nTok++;
			}
		}
	}
	
	char** lsTok = (char**)calloc(nTok, sizeof(char*));

	int j = 0;
	bInWord = false;
	for(i = 0; i<nLen; i++){
		if(bInWord){
			if(isspace(sBuf[i]))
				bInWord = false;
		}
		else{
			if(!isspace(sBuf[i])){
				lsTok[j] = sBuf + i;
				bInWord = true;
				j++;
			}
		}
		/* No matter the setting, spaces become nulls */
		if(isspace(sBuf[i])) sBuf[i] = '\0';
	}
	
	/* Apply the merge rule for things like -d output_dir, works because
	   all pointers go to single buffer */
	int k = 0;
	for(j = 0; j < nTok-1; j++){		
		if((lsTok[j][0] == '-') && (lsTok[j+1][0] != '-')){
			lsTok[j][ strlen(lsTok[j]) ] = '_';
			
			for(k = j+1; k < nTok-1; k++)  /* Merge down... */
				lsTok[k] = lsTok[k+1];
			
			nTok--;
		}
	}
	
	/* Sort the array */
	qsort(lsTok, nTok, sizeof(char*), _cmpstringp);
	
	/* Join */
	char* pWrite = sNormParam;
	for(j = 0; j < nTok; j++){
		nLen = strlen(lsTok[j]);
		memcpy(pWrite, lsTok[j], nLen);
		pWrite += nLen;
		
		if(j < nTok - 1) *pWrite = '_';
		else *pWrite = '\0';
		
		pWrite++;
	}
	free(sBuf);
	free(lsTok);
	return sNormParam;
}
