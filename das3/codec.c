/* Copyright (C) 2024 Chris Piker <chris-piker@uiowa.edu>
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

#define _POSIX_C_SOURCE 200112L

#include <assert.h>
#include <string.h>
#include <ctype.h>
#include <limits.h>

#include "value.h"
#include "log.h"
#include "util.h"     /* dasb64_encode for base64 value armoring */
#include "time.h"
#include "str.h"
#include "iter.h"

#define _das_codec_c_
#include "codec_p.h"
#include "info_p.h"
#include "value_p.h"
#undef _das_codec_c_



/* -------------------- dead, not drug off yet --------------------------------
/ * Standard separators for ragged binary real value encoding

   These all evaluate to NaN if read as a float (or double) but they are not
   the standard NaN encoding used by most libc implementations, so they can
   be used as sentinels even when normal NaN's are embedded in the stream.

   Furthermore they are palindromes, so it doesn't matter if they are read
   big-endian or little endian.  

   Lastly, the middle two bytes provide the separator number under the
   operation " *(pVal + (nItemSz / 2)) & 0x0F "
* /

const uint8_t DAS_FLOAT_SEP[DASIDX_MAX][4] = {
   {0x7f, 0x80, 0x80, 0x7f},
   {0x7f, 0x81, 0x81, 0x7f},
   {0x7f, 0x82, 0x82, 0x7f},
   {0x7f, 0x83, 0x83, 0x7f},
   {0x7f, 0x84, 0x84, 0x7f},
   {0x7f, 0x85, 0x85, 0x7f},
   {0x7f, 0x86, 0x86, 0x7f},
   {0x7f, 0x87, 0x87, 0x7f}
};

const uint8_t DAS_DOUBLE_SEP[DASIDX_MAX][8] = {
   {0x7f, 0xf8, 0x00, 0x00, 0x00, 0x00, 0xf8, 0x7f},
   {0x7f, 0xf8, 0x00, 0x81, 0x81, 0x00, 0xf8, 0x7f},
   {0x7f, 0xf8, 0x00, 0x82, 0x82, 0x00, 0xf8, 0x7f},
   {0x7f, 0xf8, 0x00, 0x83, 0x83, 0x00, 0xf8, 0x7f},
   {0x7f, 0xf8, 0x00, 0x84, 0x84, 0x00, 0xf8, 0x7f},
   {0x7f, 0xf8, 0x00, 0x85, 0x85, 0x00, 0xf8, 0x7f},
   {0x7f, 0xf8, 0x00, 0x86, 0x86, 0x00, 0xf8, 0x7f},
   {0x7f, 0xf8, 0x00, 0x87, 0x87, 0x00, 0xf8, 0x7f},
};
------------------------------------------------------------------------ */


/* Operations flags */
/* (hdr) DASENC_VALID    0x0001 / * If not 1, not a valid encoder */
#define DASENC_SWAP      0x0002 /* If set bytes must be swapped prior to IO */

#define DASENC_CAST_UP   0x0004 /* On read save in larger integral size */
                                /* on write save in smaller integral size */

#define DASENC_TEXT      0x0008 /* Input is text */
#define DASENC_PARSE     0x0010 /* Input is text that should be parsed to a value */

#define DASENC_VARSZ     0x0020 /* Input is variable size text items */

#define DASENC_CAST_DOWN 0x0040 /* On read, halt with error */
                                /* on write save in larger integral size */

#define DASENC_READER    0x0080 /* If set I'm buffer -> array, if not I'm array -> buffer */

#define DASENC_ITEMLEN   0x0100 /* Native-byte "blob": each item is a length-prefixed
                                   byte run, {N}<N bytes>, self-delimiting inside the
                                   packet.  N is ASCII decimal, unbounded (media items
                                   routinely exceed any uint16 range), stored raw into a
                                   ragged ubyte array (DASVT_BYTESEQ) or a string (DASVT_TEXT). */

/* Used in the big switch, ignores the valid bit since that's assumed by then.
   Includes ITEMLEN (0x0100) so the blob read gets its own case; existing codecs
   never set that bit, so their masked dispatch is unchanged. */
#define DASENC_MAJ_MASK  0x01FE /* Everything concerned with the input buffer */

/* Items used after the big switch */

#define DASENC_NULLTERM  0x0200 /* Input is text that should be null terminated */
#define DASENC_WRAP      0x0400 /* Wrap last dim reading a string value */

#define DASENC_EAT_SPACE 0x0800 /* Eat extra whitespace when reading data: whitespace
                                   is a value SEPARATOR (breaks a token) and is
                                   insignificant.  NOT a trim -- it destroys internal
                                   spaces ("DROP OUT" -> "DROP","OUT").  See _var_text_read
                                   (bExplicitTerm) and _fixed_text_read. */

#define DASENC_TRIM      0x4000 /* ltrim + rtrim each value: strip only LEADING and
                                   TRAILING whitespace, PRESERVE internal spaces (so a
                                   terminator-bounded "DROP OUT" survives).  Distinct from
                                   EAT_SPACE above -- that treats space as a separator; this
                                   only removes cosmetic pad around a value whose bounds come
                                   from valTerm/idxTerm/width.  Default-on for var-width utf8. */

#define DASENC_BOOL      0x1000 /* Boolean text: map the glyphs T, F and * to
                                   1, 0 and fill.  Booleans have no in-band sentinel
                                   value, so they can't ride the numeric printf-format
                                   path; they use a dedicated glyph map in the
                                   read/write loops instead. */

#define DASENC_BASE64    0x2000 /* A DASENC_ITEMLEN field whose bytes are base64
                                   ASCII-armored on the wire (RFC 4648) -- the
                                   text-stream cousin of raw "blob".  Storage is the
                                   same decoded ubyte run; only the {N} field content
                                   differs (armored chars vs raw bytes).  Modifier on
                                   ITEMLEN, so it rides outside DASENC_MAJ_MASK. */

/* Maximum bytes in a single TERMINATOR-framed variable-length TEXT run item.
   This bounds the per-item overflow alloc in _var_text_read so a malformed stream
   (a value whose terminator never arrives) can't drive an unbounded calloc.  It is
   a defensive parse bound, not a wire-format limit: length-prefixed native-byte
   blobs (DASENC_ITEMLEN, {N}<bytes>) carry arbitrarily large media and are NOT
   subject to this cap -- that's their whole reason for existing. */
#define DASENC_MAX_ITEM  65534

/* EAT_SPACE means "surrounding whitespace is insignificant formatting here"

   Note: It doubles as the whitespace-significant discriminator for the decoder,
	      see bExplicitTerm in _var_text_read.

	Take the case that valTerm=" " in packet data.  In that case a single space
	read right-aways for the item bytes is an immediate item terminator. So
	that means we had no item.  */
void DasCodec_eatSpace(DasCodec* pThis, bool bEat){
	if(bEat)
		pThis->uProc |= DASENC_EAT_SPACE;
	else
		pThis->uProc = pThis->uProc & (~DASENC_EAT_SPACE);
}

/* Override the default-on ltrim+rtrim (DASENC_TRIM) for a var-width utf8 field.
   Read-side only: trimming happens as values are decoded (_var_text_read);
   encode never re-trims. */
void DasCodec_setTrim(DasCodec* pThis, bool bTrim){
	if(bTrim)
		pThis->uProc |= DASENC_TRIM;
	else
		pThis->uProc = pThis->uProc & (~DASENC_TRIM);
}

bool DasCodec_isTrim(const DasCodec* pThis){
	return (pThis->uProc & DASENC_TRIM) != 0;
}

#define ENCODER_SETUP_ERROR "Logic error in encoder setup"

/* Change the external format info for a codec, very useful for das3_text! */
das_errcode DasCodec_update(
	bool bRead, DasCodec* pThis, DasAry* pAry, const char* sEncType,
	int16_t nSzEach, uint8_t cSep, DasUnits epoch, const char* sOutFmt
){
	/* Can't just point to existing items, memset is going to erase them! */
	DasAry* _pOldAry = pThis->pAry;            /* okay, is external */
	bool _bHadRef = DasCodec_isValid(pThis);   /* init took a ref only if valid */
	DasAry* _pAry = (pAry != NULL) ? pAry : _pOldAry;
	const char* _sSemantic = pThis->sSemantic; /* a singleton pointer survives the memset */

	const char* _sEncType = (sEncType != NULL) ? sEncType : pThis->sEncType;  /* singleton survives memset */

	int _nSzEach     = (nSzEach != 0)  ? nSzEach : pThis->nBufValSz;
	char _cSep       = (cSep != '\0')  ? cSep    : pThis->sSepSet[0];
	DasUnits _epoch = (epoch != NULL) ? epoch   : pThis->timeUnits;

	char _sOutFmt[DASENC_FMT_SZ] =   {'\0'};
	strncpy(_sOutFmt, (sOutFmt != NULL)  ?  sOutFmt  : pThis->sOutFmt,  DASENC_FMT_SZ - 1);

	/* I have to know is some array indices are internal or external since it
	   affects which terminator types I use for those indices.  String have an
	   internal index and use the valTerm on the last array index. */
	uint8_t _nExtRagged = pThis->nExtRagged;

	/* The idxTerm run terminators are declared stream structure, as durable as
	   nExtRagged; init only re-derives the value framing (sSepSet[0]). */
	uint8_t _nSep = pThis->nSep;
	char _sRunTerms[DASIDX_MAX];
	memcpy(_sRunTerms, pThis->sSepSet + 1, DASIDX_MAX - 1);

	/* trim is a durable field policy (from <packet trim="...">), not something to
	   re-derive from the encoding */
	bool _bTrim = (pThis->uProc & DASENC_TRIM) != 0;

	/* init's memset would orphan the long-value scratch buffer */
	if(pThis->pOverflow){ free(pThis->pOverflow); pThis->pOverflow = NULL; }
	pThis->uOverflow = 0;

	das_errcode nRet = init_DasCodec(
		bRead, pThis, _pAry, _sSemantic, _sEncType, _nSzEach, _cSep, _epoch, _sOutFmt
	);

	/* init memset the codec, orphaning the array reference the OLD codec held,
	   then took a fresh one on success.  Drop the orphan either way; the owning
	   dataset holds its own reference so the array can't free out from under a
	   live model. */
	if(_bHadRef && (_pOldAry != NULL)) dec_DasAry(_pOldAry);

	pThis->nExtRagged = _nExtRagged;
	if(_nSep > 1){
		memcpy(pThis->sSepSet + 1, _sRunTerms, DASIDX_MAX - 1);
		pThis->nSep = _nSep;
	}
	DasCodec_setTrim(pThis, _bTrim);
	return nRet;
}

/* Perform various checks to see if this is even possible */ 
das_errcode init_DasCodec(
   bool bRead, DasCodec* pThis, DasAry* pAry, const char* sSemantic, 
   const char* sEncType, int16_t nSzEach, uint8_t cSep, DasUnits epoch, 
   const char* sOutFmt
){
	memset(pThis, 0, sizeof(DasCodec));  
	pThis->sSepSet[0] = cSep; pThis->nSep = 1;
	pThis->pAry = pAry;
	pThis->nBufValSz = nSzEach;
	assert(pAry != NULL);

	if(bRead) pThis->uProc |= DASENC_READER;

	/* Canonicalize the encoding to its DAS_ENC_* singleton on store (NULL if unknown);
	   the dispatch below then compares by pointer identity. */
	pThis->sEncType = das_enc_fromStr(sEncType);

	/* Canonicalize the semantic to its DAS_SEM_* singleton on store (NULL if unknown),*/
	pThis->sSemantic = das_sem_fromStr(sSemantic);

	if(sOutFmt != NULL)
		strncpy(pThis->sOutFmt, sOutFmt, DASENC_FMT_SZ-1);

	if(nSzEach == 0)
		return daserrf(DASERR_ENC, "Invalid item size in buffer: 0");
	if(nSzEach == DASCODEC_ITEM_LEN){
		pThis->bItemLen = true;
		/* In-packet item lengths are the length-prefixed {N} framing shared by raw
		   bytes, their base64-armored text cousin, and utf8 strings.  The codec is set
		   up after the common array bookkeeping below. */
		if((pThis->sEncType != DASENC_RAW)&&(pThis->sEncType != DASENC_B64)&&
		   (pThis->sEncType != DASENC_UTF8))
			return daserrf(DASERR_ENC,
				"In-packet item lengths {N} are only supported for encoding=\"raw\", "
				"\"base64\" or \"utf8\", not \"%s\"", (sEncType ? sEncType : "")
			);
	}
	else{
		pThis->bItemLen = false;
	}

	bool bDateTime = false;

	/* Makes the code below shorter */
	das_vt vtAry = DasAry_vt( pThis->pAry ); 

	/* Save off the value size for the array */
	pThis->nAryValSz = dasvt_size(vtAry);

	ptrdiff_t aShape[DASIDX_MAX] = {0};
	int nRank = DasAry_shape(pThis->pAry, aShape);
	ptrdiff_t nLastIdxSz = aShape[nRank - 1];

	/* Native-byte blob: {N}<bytes> length-prefixed items read straight into a ragged
	   ubyte array.  Storage is always ubyte (DASVT_BYTESEQ and DASVT_TEXT both flatten to it);
	   the semantic only decides whether we NUL-terminate.  Each item closes its own
	   ragged inner run at decode time (markEnd), so the array must be ragged rank 2+. */
	if(pThis->bItemLen){
		if((vtAry != DASVT_UBYTE)&&(vtAry != DASVT_BYTE))
			goto UNSUPPORTED_READ;
		if((nLastIdxSz != DASIDX_RAGGED)||(nRank < 2))
			return daserrf(DASERR_ENC,
				"A {N} length-prefixed array needs a ragged inner index; array %s is not "
				"ragged rank 2+", DasAry_id(pThis->pAry)
			);
		/* Every length-prefixed codec reads and writes the same way (the switch keys
		   on DASENC_ITEMLEN) into the same ragged ubyte array.  The encodings differ
		   only in how the rest of the library sees them:
		     vtBuf  the buffer value type the owning DasDs and its users see: text
		            for utf8, a byte sequence for raw and base64.
		     TEXT   for text fields, a variable length set of items stops on an index
		            terminator or the edge of the packet, not a run-length tag, and
		            values are trimmed by default like terminated text. */
		pThis->uProc |= DASENC_ITEMLEN;
		if(pThis->sEncType == DASENC_UTF8){
			if(pThis->sSemantic != DASSEM_TEXT)
				goto UNSUPPORTED_READ;
			pThis->vtBuf = DASVT_TEXT;
			pThis->uProc |= (DASENC_TEXT | DASENC_TRIM);
		}
		else{
			pThis->vtBuf = DASVT_BYTESEQ;
			if(pThis->sEncType == DASENC_B64)
				pThis->uProc |= DASENC_BASE64;
		}
		/* NUL-terminate only a genuine string target.  The AS_* flags nest
		   (AS_SUBSEQ 0x1 < FILL_TERM 0x3 < AS_STRING 0x7), so a plain byte-seq
		   (0x1) tests truthy against a loose "& AS_STRING" -- require the exact
		   AS_STRING bits or a blob would pick up a spurious trailing NUL. */
		if((DasAry_usage(pThis->pAry) & DASARY_AS_STRING) == DASARY_AS_STRING)
			pThis->uProc |= DASENC_NULLTERM;  /* blob-into-string stays C-string safe */
		goto SUPPORTED;
	}

	/* Figure out the encoding of data in the external buffer
	   first handle the integral types */
	bool bIntegral = false;
	if(pThis->sEncType == DASENC_BEINT){
		switch(nSzEach){
		case 8: pThis->vtBuf = DASVT_LONG;  break;
		case 4: pThis->vtBuf = DASVT_INT;   break;
		case 2: pThis->vtBuf = DASVT_SHORT; break;
		case 1: pThis->vtBuf = DASVT_BYTE;  break;
		default:  goto BAD_FORMAT;
		}
#ifdef DASHOST_LSB_FIRST
		pThis->uProc |= DASENC_SWAP;
#endif
		bIntegral = true;
	}
	else if(pThis->sEncType == DASENC_LEINT){
		switch(nSzEach){
		case 8: pThis->vtBuf = DASVT_LONG;  break;
		case 4: pThis->vtBuf = DASVT_INT;   break;
		case 2: pThis->vtBuf = DASVT_SHORT; break;
		case 1: pThis->vtBuf = DASVT_BYTE;  break;
		default:  goto BAD_FORMAT;
		}
		bIntegral = true;
	}
	else if(pThis->sEncType == DASENC_BEUINT){
		switch(nSzEach){
		case 8: pThis->vtBuf = DASVT_ULONG;  break;
		case 4: pThis->vtBuf = DASVT_UINT;   break;
		case 2: pThis->vtBuf = DASVT_USHORT; break;
		case 1: pThis->vtBuf = DASVT_UBYTE;  break;
		default:  goto BAD_FORMAT;
		}
#ifdef DASHOST_LSB_FIRST
		pThis->uProc |= DASENC_SWAP;
#endif
		bIntegral = true;
	}
	else if(pThis->sEncType == DASENC_LEUINT){
		switch(nSzEach){
		case 8: pThis->vtBuf = DASVT_ULONG;  break;
		case 4: pThis->vtBuf = DASVT_UINT;   break;
		case 2: pThis->vtBuf = DASVT_USHORT; break;
		case 1: pThis->vtBuf = DASVT_UBYTE;  break;
		default:  goto BAD_FORMAT;
		}
		bIntegral = true;
	}
	else if(pThis->sEncType == DASENC_BEREAL){
		switch(nSzEach){
		case 8: pThis->vtBuf = DASVT_DOUBLE;  break;
		case 4: pThis->vtBuf = DASVT_FLOAT;   break;
		default:  goto BAD_FORMAT;
		}
#ifdef DASHOST_LSB_FIRST
		pThis->uProc |= DASENC_SWAP;
#endif
		bIntegral = true;
	}
	else if(pThis->sEncType == DASENC_LEREAL){
		switch(nSzEach){
		case 8: pThis->vtBuf = DASVT_DOUBLE;  break;
		case 4: pThis->vtBuf = DASVT_FLOAT;   break;
		default:  goto BAD_FORMAT;
		}
		bIntegral = true;
	}
	else if(pThis->sEncType == DASENC_BYTE){
		if(nSzEach != 1) goto BAD_FORMAT;
		pThis->vtBuf = DASVT_BYTE;
		bIntegral = true;
	}
	else if(pThis->sEncType == DASENC_UBYTE){
		if(nSzEach != 1) goto BAD_FORMAT;
		pThis->vtBuf = DASVT_UBYTE;
		bIntegral = true;
	}

	if(bIntegral){
		if(dasvt_size(pThis->vtBuf) > dasvt_size(vtAry)){
			if(bRead) goto UNSUPPORTED_READ;
			else pThis->uProc |= DASENC_CAST_DOWN;
		}

		/* If the array value type is floating point and the buffer type is 
		   integer, then it must be wider then the integers ??? */
		if(dasvt_isInt(pThis->vtBuf) && dasvt_isReal(vtAry)){
			if(dasvt_size(vtAry) == dasvt_size(pThis->vtBuf)){
				if(bRead) goto UNSUPPORTED_READ;
				else pThis->uProc |= DASENC_CAST_DOWN;
			}
		}

		/* I need to cast values up to a larger size, flag that */
		if(dasvt_size(pThis->vtBuf) < dasvt_size(vtAry))
			pThis->uProc |= DASENC_CAST_UP;

		goto SUPPORTED;
	}

	if(pThis->sEncType != DASENC_UTF8){
		/* goto UNSUPPORTED; */
		goto UNSUPPORTED_READ; /* <-- could use generic unsupported instead */
	}
	
	pThis->vtBuf = DASVT_TEXT;
	pThis->uProc |= DASENC_TEXT;

	if(pThis->nBufValSz < 1)
		pThis->uProc |= DASENC_VARSZ;

	/* Variable-length text with no explicit non-space separator uses whitespace as
	   the item separator: a run of 1-N whitespace bytes bounds each value (EAT_SPACE
	   drives that in _var_text_read).  This is the default when <packet> omits valTerm.
	   Gated on VARSZ so fixed-length items -- which self-bound by width and may carry
	   significant surrounding spaces (e.g. right-justified numeric fields) -- are never
	   affected.  An explicit non-space separator (cSep, e.g. ';') is left alone: it
	   keeps EAT_SPACE off, which is what enables empty-item (adjacent-sep) semantics. */
	if((pThis->uProc & DASENC_VARSZ) && ((cSep == '\0') || (cSep == ' ')))
		pThis->uProc |= DASENC_EAT_SPACE;

	/* ltrim + rtrim each value by default for variable-width utf8.  Cosmetic pad
	   around a terminator-bounded value (a pretty-printed stream) is not data, so
	   strip it while KEEPING internal spaces -- orthogonal to EAT_SPACE above, which
	   treats whitespace as a separator. */
	if(pThis->uProc & DASENC_VARSZ)
		pThis->uProc |= DASENC_TRIM;


	if(pThis->sSemantic == DASSEM_BOOL){
		/* A boolean stores in a single byte; the stream creator's fill lives there
		   like any other type.  The T, F and fill glyphs can't be a printf format,
		   so flag it for the dedicated glyph map in the read. */
		if((vtAry != DASVT_UBYTE)&&(vtAry != DASVT_BYTE))
			goto UNSUPPORTED_READ;
		pThis->uProc |= (DASENC_PARSE | DASENC_BOOL);
	}
	else if((pThis->sSemantic == DASSEM_INT)||(pThis->sSemantic == DASSEM_REAL)){
		pThis->uProc |= DASENC_PARSE;
	}
	else if(pThis->sSemantic == DASSEM_DATE){
		bDateTime = true;

		/* For datetimes stored as text, we just run it in */
		if((vtAry != DASVT_UBYTE)&&(vtAry != DASVT_BYTE)){

			pThis->uProc |= DASENC_PARSE; /* Gonna have to parse the text */

			/* If we're storing this as a datetime structure it's covered, if 
		   	we need to convert to something else the units are needed */
			if(vtAry != DASVT_TIME){
			
				if( (epoch == NULL) || (! DasUnits_isTimePoint(epoch) ) )
					goto UNSUPPORTED_READ; /* just UNSUPPORTED ? */
		
				/* Check that the array element size is big enough for the units in question 
				   If the data are not stored as text */
				if((epoch == DASUNITS_TT2000)&&(vtAry != DASVT_LONG)&&(vtAry != DASVT_DOUBLE))
					goto UNSUPPORTED_READ; /* just UNSUPPORTED ? */
				else
					if((vtAry != DASVT_DOUBLE)&&(vtAry != DASVT_FLOAT))
						goto UNSUPPORTED_READ; /* just UNSUPPORTED ? */
			}

			pThis->timeUnits = epoch;  /* In addition to parsing, we have to convert */
		}
		else{
			pThis->timeUnits = DASUNITS_UTC; /* kind of a fake placeholder unit */	
		}
	}
	else if(pThis->sSemantic == DASSEM_TEXT){

		/* Expect uByte storage for strings not DASVT_TEXT as there is no external place
			to put the string data */
		if((vtAry != DASVT_UBYTE)&&(vtAry != DASVT_BYTE))
      	/* goto UNSUPPORTED; */
      	goto UNSUPPORTED_READ;

		if(DasAry_usage(pThis->pAry) & DASARY_AS_STRING){
			pThis->uProc |= DASENC_NULLTERM;
		}

		/* If storing string data, we need to see if the last index of the array is 
		   big enough */
		if((nLastIdxSz != DASIDX_RAGGED)&&(nLastIdxSz < nSzEach)){
			/* goto UNSUPPORTED;  <-- could probably use generic one here */
			goto UNSUPPORTED_READ;
		}

		if((nLastIdxSz == DASIDX_RAGGED)&&(nRank > 1))
			pThis->uProc |= DASENC_WRAP;   /* Wrap last index for ragged strings */
	}
	else{
		/* goto UNSUPPORTED;  <-- could probably use generic one here */
		goto UNSUPPORTED_READ;
	}


	SUPPORTED:
	pThis->uProc |= DASENC_VALID;  /* Set the valid encoding bit */
	/* Grab our array ref only now that init has committed to keeping this codec.
	   Every error exit above returns before this point, so a failed init leaks
	   nothing.  Released by fini_DasCodec. */
	inc_DasAry(pThis->pAry);
	return DAS_OKAY;

	BAD_FORMAT:
		return daserrf(DASERR_ENC, "For array %s: %d byte %s encoding is not understood.",
			DasAry_id(pThis->pAry), nSzEach, sEncType
		);

	UNSUPPORTED_READ:
	if(bDateTime)
		return daserrf(DASERR_ENC, "For array %s: Can not encode/decode datetime data from buffers "
			"with encoding '%s' for items of %hd bytes each to/from an array of "
			" '%s' type elements with time units of '%s'", DasAry_id(pAry), sEncType,
			nSzEach,  dasvt_name(vtAry), epoch == NULL ? "none" : DasUnits_toStr(epoch)
		);
	else
		return daserrf(DASERR_ENC, "For array %s: Can not encode/decode '%s' data from buffers "
			"with encoding '%s' for items of %hd bytes each to/from an array of "
			" '%s' type elements", DasAry_id(pAry), (sSemantic ? sSemantic : ""), sEncType, nSzEach, dasvt_name(vtAry)
		);
}

/* Load the per-ragged-index run terminators (the idxTerm levels) onto a codec after
   it is created by DasDs_makeFixedCodec / DasDs_makeStrCodec.  

	We don't have access to DasVar here and it's index map.  Maybe a re-design is in
	order so that variables encode/decode themselves.
*/
das_errcode DasCodec_setIdxTerms(DasCodec* pThis, uint8_t nLevels, const char* sLevels)
{
	if(nLevels >= DASIDX_MAX)
		return daserrf(DASERR_ENC,
			"Too many ragged run terminators (%hhu); the max is %d", nLevels, DASIDX_MAX - 1
		);

	for(uint8_t j = 0; j < nLevels; ++j){
		if((sLevels[j] == '\0')||(sLevels[j] == '|'))
			return daserrf(DASERR_ENC,
				"Invalid run terminator at idxTerm level %hhu for array %s",
				j, DasAry_id(pThis->pAry)
			);
		pThis->sSepSet[1 + j] = sLevels[j];
	}
	pThis->nSep = (uint8_t)(1 + nLevels);

	/* Pairwise-distinct across valTerm (sSepSet[0], skipped if unset) and every level. */
	for(uint8_t a = 0; a < pThis->nSep; ++a){
		char ca = pThis->sSepSet[a];
		if(ca == '\0') continue;   /* an unset valTerm (fixed-width atoms) is fine */
		for(uint8_t b = (uint8_t)(a + 1); b < pThis->nSep; ++b){
			if(pThis->sSepSet[b] == ca)
				return daserrf(DASERR_ENC,
					"Terminator '%c' is used at two levels for array %s; valTerm and each "
					"idxTerm level must be distinct bytes", ca, DasAry_id(pThis->pAry)
				);
		}
	}
	return DAS_OKAY;
}

bool DasCodec_isReader(const DasCodec* pThis){
	return (pThis->uProc & DASENC_READER);
}

bool DasCodec_isText(const DasCodec* pThis){
	return (pThis->uProc & DASENC_TEXT) != 0;
}

const char* DasCodec_encoding(const DasCodec* pThis){ return pThis->sEncType; }

const char* DasCodec_semantic(const DasCodec* pThis){ return pThis->sSemantic; }

int DasCodec_itemBytes(const DasCodec* pThis){ return pThis->nBufValSz; }

DasAry* DasCodec_ary(const DasCodec* pThis){ return pThis->pAry; }

int DasCodec_numRagged(const DasCodec* pThis){ return pThis->nExtRagged; }

/* ************************************************************************* */
/* Terminator-bounded (idxTerm) ragged runs.  Run-count framing that is only
   discoverable in-band lives here; run-tag framing ([idx|N]) stays with the
   packet driver in datset.c, which can know those lengths up front.

	Verifies the array shape against the codec's framing before trusting it:
   the ragged indices after the record index must number exactly nExtRagged,
   plus one INTERNAL index for byte-run items (ragged strings/blobs).  The
   externals need not be contiguous -- a fixed extent may sit anywhere in the
   stack (the "*;3;*" sandwich); the run walkers bound such an index by its
   declared extent instead of by a tag or terminator.
*/

int DasCodec_findRagged(const DasCodec* pThis, int* aRagIdx)
{
	int nLvls = pThis->nExtRagged;
	if(nLvls < 1)
		return -1 * daserrf(DASERR_ENC,
			"Variable item count for array %s but the codec reports no external "
			"ragged index", DasAry_id(pThis->pAry)
		);

	ptrdiff_t aShape[DASIDX_MAX];
	int nRank = DasAry_shape(pThis->pAry, aShape);

	/* Byte-run items (ragged strings, blobs) add one ragged INTERNAL index that
	   is invisible to the variable's index map.  It is always the array's last
	   index, so a scan collects the externals first.  Any count imbalance means
	   nExtRagged (minted from index= in datset_3.c) and the actual array
	   disagree -- fail loud before mis-slicing data. */
	int nIntRagged = (pThis->uProc & (DASENC_ITEMLEN | DASENC_WRAP)) ? 1 : 0;
	int nRagged = 0;
	for(int d = 1; d < nRank; ++d){
		if(aShape[d] < 0){
			if(nRagged < nLvls)
				aRagIdx[nRagged] = d;
			++nRagged;
		}
	}
	if(nRagged != (nLvls + nIntRagged))
		return -1 * daserrf(DASERR_ENC,
			"Array %s exposes %d ragged indices beyond the record index, but the "
			"codec expects %d external ragged plus %d internal",
			DasAry_id(pThis->pAry), nRagged, nLvls, nIntRagged
		);

	return nLvls;
}

/* idxTerm level of a byte, or -1.  Level 0 is the outer-most run. */
static int _run_term_lvl(const DasCodec* pThis, char c)
{
	for(uint8_t t = 1; t < pThis->nSep; ++t)
		if(c == pThis->sSepSet[t]) return (int)(t - 1);
	return -1;
}

/* The framing plan for a terminator-bounded run walk, determines: 
	
	1. which array index each declared terminator closes 
	2. and each index's declared extent (if any)

	The idxTerm list is all-or-nothing: either one terminator per ragged index,
	or one for all the indices, even the fixed ones.  Any other combination
	is indeterminate. The two coincide when no fixed extent interrupts a
	ragged set. 

   Fills: 
     aShape (declared extents, < 0 ragged), 
     aTerm (terminator byte per index, NUL = closes by count), and 
     aTermIdx (terminator level -> index).

   Returns: the walk depth, aka the inner-most ragged index, or a negative 
            das error. 
*/
static int _run_walk_plan(
	const DasCodec* pThis, ptrdiff_t* aShape, char* aTerm, int* aTermIdx
){
	int aRagIdx[DASIDX_MAX];
	int nLvls = DasCodec_findRagged(pThis, aRagIdx);
	if(nLvls < 0)
		return nLvls;
	int dLast = aRagIdx[nLvls - 1];

	DasAry_shape(pThis->pAry, aShape);
	memset(aTerm, 0, DASIDX_MAX);

	int nTerms = pThis->nSep - 1;
	if(nTerms == nLvls){
		for(int t = 0; t < nTerms; ++t){
			aTerm[aRagIdx[t]] = pThis->sSepSet[1 + t];
			aTermIdx[t] = aRagIdx[t];
		}
	}
	else if(nTerms == dLast){
		for(int t = 0; t < nTerms; ++t){
			aTerm[1 + t] = pThis->sSepSet[1 + t];
			aTermIdx[t] = 1 + t;
		}
	}
	else
		return -1 * daserrf(DASERR_ENC,
			"Codec for array %s has %d run terminator(s); the array needs %d (one "
			"per ragged index) or %d (one per index down to the inner-most ragged)",
			DasAry_id(pThis->pAry), nTerms, nLvls, dLast
		);
	return dLast;
}

/* Close the run along index d.  

   Only a ragged index tells the array (a fixed extent rolls its parent by count
   on the next append, see array.c _newIndexInfo).

   Fixed counts don't need a terminator, ones that have them anyway are referred
   to as "decorated" indexes.

   Closing a run completes one element at d-1, so the close cascades outward
   through every undecorated fixed index that just filled, and stops at a ragged
   or decorated index -- those close only on their own terminator.

   Returns 1 when the record's own run (index 1) closed, 0 to keep reading, or a
   negative das error. 
*/
static int _close_run(
	DasCodec* pThis, const ptrdiff_t* aShape, const char* aTerm, int* aRun, int d
){
	while(true){
		if(aShape[d] < 0)
			DasAry_markEnd(pThis->pAry, d);
		aRun[d] = 0;
		if(d == 1)
			return 1;
		--d;
		aRun[d] += 1;
		if(aShape[d] < 0)
			return 0;
		if(aTerm[d] != '\0'){
			if(aRun[d] > aShape[d])
				return -1 * daserrf(DASERR_ENC,
					"Too many sub-runs (%d) for the fixed extent %td at index %d of "
					"array %s", aRun[d], aShape[d], d, DasAry_id(pThis->pAry)
				);
			return 0;
		}
		if(aRun[d] < aShape[d])
			return 0;
	}
}

/* A terminator (or the packet edge) also closes OPEN runs deeper than its own
   index (the collapsed form).

   Collapse is run inner-most first so each markEnd sees a settled child.  

   A deeper run with no pending children was already explicitly closed.  If 
   a terminator was specified anyway, just skip it.  

   An open FIXED run absorbed this way must be exactly full: partial means
   the packet content disagrees with the declared extent.  

   Returns 0/1/negative as _close_run. 
*/
static int _close_deeper(
	DasCodec* pThis, const ptrdiff_t* aShape, const char* aTerm, int* aRun,
	int dCeil, int dLast
){
	for(int e = dLast; e > dCeil; --e){
		if(aRun[e] == 0)
			continue;
		if((aShape[e] >= 0) && (aRun[e] != (int)aShape[e]))
			return -1 * daserrf(DASERR_ENC,
				"Fixed extent at index %d of array %s closed with %d of %td "
				"sub-runs", e, DasAry_id(pThis->pAry), aRun[e], aShape[e]
			);
		int nDone = _close_run(pThis, aShape, aTerm, aRun, e);
		if(nDone != 0)
			return nDone;
	}
	return 0;
}

int DasCodec_decodeRuns(
	DasCodec* pThis, const uint8_t* pBuf, int nBufLen, bool bLastVar, int* pValsRead
){
	if(!DasCodec_isText(pThis) || (pThis->nSep < 2))
		return -1 * daserrf(DASERR_ENC,
			"Codec for array %s carries no run terminators", DasAry_id(pThis->pAry)
		);

	ptrdiff_t aShape[DASIDX_MAX];
	char aTerm[DASIDX_MAX];
	int aTermIdx[DASIDX_MAX];
	int dLast = _run_walk_plan(pThis, aShape, aTerm, aTermIdx);
	if(dLast < 0)
		return dLast;

	/* aRun[d] counts what the current run along index d has accumulated:
	   decoded values at the walk's inner-most index, completed child runs
	   above it. */
	int aRun[DASIDX_MAX] = {0};
	int nUsed = 0;
	int nVals = 0;
	int nDone = 0;

	while(true){
		/* Look ahead past cosmetic pad for a terminator.  Pad is only consumed
		   when a terminator follows it; otherwise it stays with the next value so
		   a fixed-width field starts on its true first byte.  A '\n' or space
		   that IS a declared terminator never reads as pad. */
		int nPeek = nUsed;
		while((nPeek < nBufLen) && isspace((unsigned char)pBuf[nPeek])
		      && (_run_term_lvl(pThis, (char)pBuf[nPeek]) < 0))
			++nPeek;

		bool bEdge = (nPeek >= nBufLen);
		int iLvl = bEdge ? -1 : _run_term_lvl(pThis, (char)pBuf[nPeek]);

		if(bEdge){
			/* The packet edge is the stream index's terminator (i.e index `i`).
			   It closes every run still open, but only the packet's last variable
			   may lean on it, and it really shouldn't do so.  Any earlier 
			   variable in the packet just ate the next variable's bytes! */
			if(!bLastVar)
				return -1 * daserrf(DASERR_ENC,
					"Ran off the packet edge reading ragged runs for array %s, which "
					"is not the last variable in the packet; missing run terminator?",
					DasAry_id(pThis->pAry)
				);
			while(nDone == 0){
				int e = dLast;
				while((e >= 1) && (aRun[e] == 0)) --e;
				if(e < 1)
					return -1 * daserrf(DASERR_NOTIMP,
						"Zero-length ragged run is not supported for array %s: "
						"sub-runs must have >= 1 element (see notes/das3_roadmap.md)",
						DasAry_id(pThis->pAry)
					);
				if((aShape[e] >= 0) && (aRun[e] != (int)aShape[e]))
					return -1 * daserrf(DASERR_ENC,
						"Packet ended with %d of %td sub-runs for the fixed extent at "
						"index %d of array %s", aRun[e], aShape[e], e,
						DasAry_id(pThis->pAry)
					);
				nDone = _close_run(pThis, aShape, aTerm, aRun, e);
				if(nDone < 0)
					return nDone;
			}
			nUsed = nPeek;
			break;
		}

		if(iLvl >= 0){
			int dTerm = aTermIdx[iLvl];
			nDone = _close_deeper(pThis, aShape, aTerm, aRun, dTerm, dLast);
			if(nDone < 0)
				return nDone;
			if(nDone == 0){
				/* the terminator's own run.  A decorated fixed extent must be
				   exactly full; a ragged run must be non-empty: a terminator with
				   nothing since the last close at its index is a zero-length run. */
				if(aShape[dTerm] >= 0){
					if(aRun[dTerm] != (int)aShape[dTerm])
						return -1 * daserrf(DASERR_ENC,
							"Terminator '%c' closed the fixed extent at index %d of "
							"array %s with %d of %td sub-runs", aTerm[dTerm], dTerm,
							DasAry_id(pThis->pAry), aRun[dTerm], aShape[dTerm]
						);
				}
				else if(aRun[dTerm] == 0)
					return -1 * daserrf(DASERR_NOTIMP,
						"Zero-length ragged run (array index %d) is not supported for "
						"array %s: sub-runs must have >= 1 element (see "
						"notes/das3_roadmap.md)", dTerm, DasAry_id(pThis->pAry)
					);
				nDone = _close_run(pThis, aShape, aTerm, aRun, dTerm);
				if(nDone < 0)
					return nDone;
			}
			nUsed = nPeek + 1;
			if(nDone == 1)
				break;      /* this variable's whole run set is closed */
			continue;
		}

		/* Next token is a value.  Decode from nUsed, not nPeek: leading pad is
		   the value reader's business (part of a fixed-width field, or lead-in
		   the var-width reader strips per its own EAT_SPACE/TRIM rules). */
		int nGot = 0;
		int nUnread = DasCodec_decode(pThis, pBuf + nUsed, nBufLen - nUsed, 1, &nGot);
		if(nUnread < 0)
			return nUnread;
		int nConsumed = (nBufLen - nUsed) - nUnread;
		if(nConsumed < 1)
			return -1 * daserrf(DASERR_ENC,
				"No progress reading a ragged run for array %s", DasAry_id(pThis->pAry)
			);
		nUsed += nConsumed;
		aRun[dLast] += nGot;
		nVals += nGot;
	}

	if(pValsRead != NULL)
		*pValsRead = nVals;
	return nBufLen - nUsed;
}

/* ************************************************************************* */

void DasCodec_postBlit(DasCodec* pThis, DasAry* pAry){
	pThis->bResLossWarn = false; /* Clear resolution loss warning flag */
	pThis->pAry = pAry;          /* Repoint to my internal array */
	if(DasCodec_isValid(pThis))  /* Grab my own ref: the blit copied a pointer, not */
		inc_DasAry(pAry);         /* a reference, so take one now (like init_DasCodec).
	                                Released by fini_DasCodec, which also keys on
	                                VALID. */
	pThis->pOverflow = NULL;     /* Reset the overflow buffer */
	pThis->uOverflow = 0;
}


/* ************************************************************************* */
void fini_DasCodec(DasCodec* pThis){
	if(pThis->pOverflow)
		free(pThis->pOverflow);

	/* A failed init sets pAry but takes no reference, VALID marks the ref */
	if(pThis->pAry && DasCodec_isValid(pThis))
		dec_DasAry(pThis->pAry);

	memset(pThis, 0, sizeof(DasCodec));
}

/* ************************************************************************* */
/* Read helper */

static das_errcode _swap_read(uint8_t* pDest, const uint8_t* pSrc, size_t uVals, int nSzEa){
   /* Now swap and write */
	uint8_t uSwap[8];

	switch(nSzEa){
	case 2:
		for(size_t u = 0; u < (uVals*2); u += 2){
			uSwap[0] = pSrc[u+1];
			uSwap[1] = pSrc[u];
			*((uint16_t*)(pDest + u)) = *((uint16_t*)uSwap);
		}
		break;
	case 4:
		for(size_t u = 0; u < (uVals*4); u += 4){
			uSwap[0] = pSrc[u+3];
			uSwap[1] = pSrc[u+2];
			uSwap[2] = pSrc[u+1];
			uSwap[3] = pSrc[u];
			*((uint32_t*)(pDest + u)) = *((uint32_t*)uSwap);
		}
		break;
	case 8:
		for(size_t u = 0; u < (uVals*8); u += 8){
			uSwap[0] = pSrc[u+7];
			uSwap[1] = pSrc[u+6];
			uSwap[2] = pSrc[u+5];
			uSwap[3] = pSrc[u+4];
			uSwap[4] = pSrc[u+3];
			uSwap[5] = pSrc[u+2];
			uSwap[6] = pSrc[u+1];
			uSwap[7] = pSrc[u];
			*((uint64_t*)(pDest + u)) = *((uint64_t*)uSwap);
		}
		break;
	default:
		return daserrf(DASERR_ENC, "Logic error");
	}
	return DAS_OKAY;
}

/* ************************************************************************* */
/* Read helper */

/* TODO: Refactor via dasval_convert */
static das_errcode _cast_read(
	uint8_t* pDest, const uint8_t* pSrc, size_t uVals, das_vt vtAry, das_vt vtBuf
){
	size_t v;
	switch(vtAry){
	case DASVT_DOUBLE:
		switch(vtBuf){
		case DASVT_UBYTE:  for(v=0; v<uVals; ++v) *((double*)(pDest + 8*v)) = pSrc[v];                    break;
		case DASVT_BYTE:   for(v=0; v<uVals; ++v) *((double*)(pDest + 8*v)) = *((  int8_t*)(pSrc + v  )); break;
		case DASVT_USHORT: for(v=0; v<uVals; ++v) *((double*)(pDest + 8*v)) = *((uint16_t*)(pSrc + v*2)); break;
		case DASVT_SHORT:  for(v=0; v<uVals; ++v) *((double*)(pDest + 8*v)) = *(( int16_t*)(pSrc + v*2)); break;
		case DASVT_UINT:   for(v=0; v<uVals; ++v) *((double*)(pDest + 8*v)) = *((uint32_t*)(pSrc + v*4)); break;
		case DASVT_INT:    for(v=0; v<uVals; ++v) *((double*)(pDest + 8*v)) = *(( int32_t*)(pSrc + v*4)); break;
		case DASVT_FLOAT:  for(v=0; v<uVals; ++v) *((double*)(pDest + 8*v)) = *((   float*)(pSrc + v*4)); break;
		default: return daserrf(DASERR_ENC, ENCODER_SETUP_ERROR);
		}
		return DAS_OKAY;
	case DASVT_LONG:
		switch(vtBuf){
		case DASVT_UBYTE:  for(v=0; v<uVals; ++v) *((int64_t*)(pDest + 8*v)) = pSrc[v];                    break;
		case DASVT_BYTE:   for(v=0; v<uVals; ++v) *((int64_t*)(pDest + 8*v)) = *((  int8_t*)(pSrc + v  )); break;
		case DASVT_USHORT: for(v=0; v<uVals; ++v) *((int64_t*)(pDest + 8*v)) = *((uint16_t*)(pSrc + v*2)); break;
		case DASVT_SHORT:  for(v=0; v<uVals; ++v) *((int64_t*)(pDest + 8*v)) = *(( int16_t*)(pSrc + v*2)); break;
		case DASVT_UINT:   for(v=0; v<uVals; ++v) *((int64_t*)(pDest + 8*v)) = *((uint32_t*)(pSrc + v*4)); break;
		case DASVT_INT:    for(v=0; v<uVals; ++v) *((int64_t*)(pDest + 8*v)) = *(( int32_t*)(pSrc + v*4)); break;
		default: return daserrf(DASERR_ENC, ENCODER_SETUP_ERROR);	
		}
		return DAS_OKAY;
	case DASVT_ULONG:
		switch(vtBuf){
		case DASVT_UBYTE:  for(v=0; v<uVals; ++v) *((uint64_t*)(pDest + 8*v)) = pSrc[v];                    break;
		case DASVT_USHORT: for(v=0; v<uVals; ++v) *((uint64_t*)(pDest + 8*v)) = *((uint16_t*)(pSrc + v*2)); break;
		case DASVT_UINT:   for(v=0; v<uVals; ++v) *((uint64_t*)(pDest + 8*v)) = *((uint32_t*)(pSrc + v*4)); break;
		default: return daserrf(DASERR_ENC, ENCODER_SETUP_ERROR);	
		}
		return DAS_OKAY;
	case DASVT_FLOAT:
		switch(vtBuf){
		case DASVT_UBYTE:  for(v=0; v<uVals; ++v) *((float*)(pDest + 4*v)) = pSrc[v];                    break;
		case DASVT_BYTE:   for(v=0; v<uVals; ++v) *((float*)(pDest + 4*v)) = *((  int8_t*)(pSrc + v  )); break;
		case DASVT_USHORT: for(v=0; v<uVals; ++v) *((float*)(pDest + 4*v)) = *((uint16_t*)(pSrc + v*2)); break;
		case DASVT_SHORT:  for(v=0; v<uVals; ++v) *((float*)(pDest + 4*v)) = *(( int16_t*)(pSrc + v*2)); break;
		default: return daserrf(DASERR_ENC, ENCODER_SETUP_ERROR);
		}
		return DAS_OKAY;
	case DASVT_INT:
		switch(vtBuf){
		case DASVT_UBYTE:  for(v=0; v<uVals; ++v) *((int32_t*)(pDest + 4*v)) = pSrc[v];                    break;
		case DASVT_BYTE:   for(v=0; v<uVals; ++v) *((int32_t*)(pDest + 4*v)) = *((  int8_t*)(pSrc + v  )); break;
		case DASVT_USHORT: for(v=0; v<uVals; ++v) *((int32_t*)(pDest + 4*v)) = *((uint16_t*)(pSrc + v*2)); break;
		case DASVT_SHORT:  for(v=0; v<uVals; ++v) *((int32_t*)(pDest + 4*v)) = *(( int16_t*)(pSrc + v*2)); break;
		default: return daserrf(DASERR_ENC, ENCODER_SETUP_ERROR);	
		}
		return DAS_OKAY;
	case DASVT_UINT:
		switch(vtBuf){
		case DASVT_UBYTE:  for(v=0; v<uVals; ++v) *((uint32_t*)(pDest + 4*v)) = pSrc[v];                    break;
		case DASVT_USHORT: for(v=0; v<uVals; ++v) *((uint32_t*)(pDest + 4*v)) = *((uint16_t*)(pSrc + v*2)); break;
		default: return daserrf(DASERR_ENC, ENCODER_SETUP_ERROR);	
		}
		return DAS_OKAY;
	case DASVT_SHORT:
		switch(vtBuf){
		case DASVT_UBYTE:  for(v=0; v<uVals; ++v) *((int16_t*)(pDest + 2*v)) = pSrc[v];                  break;
		case DASVT_BYTE:   for(v=0; v<uVals; ++v) *((int16_t*)(pDest + 2*v)) = *((int8_t*)(pSrc + v  )); break;
		default: return daserrf(DASERR_ENC, ENCODER_SETUP_ERROR);	
		}
		return DAS_OKAY;
	case DASVT_USHORT:
		switch(vtBuf){
		case DASVT_UBYTE:  for(v=0; v<uVals; ++v) *((uint16_t*)(pDest + 2*v)) = pSrc[v]; break;
		default: return daserrf(DASERR_ENC, ENCODER_SETUP_ERROR);	
		}
		return DAS_OKAY;
	default:
		break;
	}
	return daserrf(DASERR_ENC, ENCODER_SETUP_ERROR);	
}

/* ************************************************************************* */
/* Read helper */

/* TODO: Refactor via dasval_convert */

#define _SWP2(p) val[0] = *(p+1); val[1] = *(p)
#define _SWP4(p) val[0] = *(p+3); val[1] = *(p+2); val[2] = *(p+1); val[3] = *(p)

static das_errcode _swap_cast_read(
	uint8_t* pDest, const uint8_t* pSrc, size_t uVals, das_vt vtAry, das_vt vtBuf
){
	size_t v;
	uint8_t val[8];

	switch(vtAry){
	case DASVT_DOUBLE:
		switch(vtBuf){
		case DASVT_USHORT: for(v=0; v<uVals; ++v){ _SWP2(pSrc + v*2); *((double*)(pDest + 8*v)) = *((uint16_t*)val); } break;
		case DASVT_SHORT:  for(v=0; v<uVals; ++v){ _SWP2(pSrc + v*2); *((double*)(pDest + 8*v)) = *(( int16_t*)val); } break;
		case DASVT_UINT:   for(v=0; v<uVals; ++v){ _SWP4(pSrc + v*4); *((double*)(pDest + 8*v)) = *((uint32_t*)val); } break;
		case DASVT_INT:    for(v=0; v<uVals; ++v){ _SWP4(pSrc + v*4); *((double*)(pDest + 8*v)) = *(( int32_t*)val); } break;
		case DASVT_FLOAT:  for(v=0; v<uVals; ++v){ _SWP4(pSrc + v*4); *((double*)(pDest + 8*v)) = *((   float*)val); } break;
		default: return daserrf(DASERR_ENC, ENCODER_SETUP_ERROR);
		}
		return DAS_OKAY;
	case DASVT_LONG:
		switch(vtBuf){
		case DASVT_USHORT: for(v=0; v<uVals; ++v){ _SWP2(pSrc + v*2); *((int64_t*)(pDest + 8*v)) = *((uint16_t*)val); } break;
		case DASVT_SHORT:  for(v=0; v<uVals; ++v){ _SWP2(pSrc + v*2); *((int64_t*)(pDest + 8*v)) = *(( int16_t*)val); } break;
		case DASVT_UINT:   for(v=0; v<uVals; ++v){ _SWP4(pSrc + v*4); *((int64_t*)(pDest + 8*v)) = *((uint32_t*)val); } break;
		case DASVT_INT:    for(v=0; v<uVals; ++v){ _SWP4(pSrc + v*4); *((int64_t*)(pDest + 8*v)) = *(( int32_t*)val); } break;
		default: return daserrf(DASERR_ENC, ENCODER_SETUP_ERROR);	
		}
		return DAS_OKAY;
	case DASVT_ULONG:
		switch(vtBuf){
		case DASVT_USHORT: for(v=0; v<uVals; ++v){ _SWP2(pSrc + v*2); *((uint64_t*)(pDest + 8*v)) = *((uint16_t*)val); } break;
		case DASVT_UINT:   for(v=0; v<uVals; ++v){ _SWP4(pSrc + v*4); *((uint64_t*)(pDest + 8*v)) = *((uint32_t*)val); } break;
		default: return daserrf(DASERR_ENC, ENCODER_SETUP_ERROR);	
		}
		return DAS_OKAY;
	case DASVT_FLOAT:
		switch(vtBuf){
		case DASVT_USHORT: for(v=0; v<uVals; ++v){ _SWP2(pSrc + v*2); *((float*)(pDest + 4*v)) = *((uint16_t*)val); } break;
		case DASVT_SHORT:  for(v=0; v<uVals; ++v){ _SWP2(pSrc + v*2); *((float*)(pDest + 4*v)) = *(( int16_t*)val); } break;
		default: return daserrf(DASERR_ENC, ENCODER_SETUP_ERROR);
		}
		return DAS_OKAY;
	case DASVT_INT:
		switch(vtBuf){
		case DASVT_USHORT: for(v=0; v<uVals; ++v){ _SWP2(pSrc + v*2); *((int32_t*)(pDest + 4*v)) = *((uint16_t*)val); } break;
		case DASVT_SHORT:  for(v=0; v<uVals; ++v){ _SWP2(pSrc + v*2); *((int32_t*)(pDest + 4*v)) = *(( int16_t*)val); } break;
		default: return daserrf(DASERR_ENC, ENCODER_SETUP_ERROR);	
		}
		return DAS_OKAY;
	case DASVT_UINT:
		if(vtBuf == DASVT_USHORT){
			for(v=0; v<uVals; ++v){ _SWP2(pSrc + v*2); *((uint32_t*)(pDest + 4*v)) = *((uint16_t*)val); } 
			return DAS_OKAY;
		}
		break;
	default:
		break;
	}

	return daserrf(DASERR_ENC, ENCODER_SETUP_ERROR);	
}

/* ************************************************************************ */
/* Helper for helpers */

static int _convert_n_store_text(DasCodec* pThis, const char* sValue)
{
	uint8_t aValue[sizeof(DasTime)];

	das_vt vtAry = DasAry_vt(pThis->pAry);

	/* Booleans are a glyph map, not a numeric parse.  An empty field or one of the
	   fill glyphs '*' (canonical), '?' or '-' is fill; everything else goes through
	   the liberal dasstr_toBool (T/true/1/Y ... -> true, F/false/0/N ... -> false)
	   and stores 1 or 0.  Liberal-in/canonical-out: we accept the small fill set
	   but the writer only ever emits '*'.  Garbage still errors (it's neither a
	   bool value nor a known fill glyph) -- we don't silently swallow it as fill. */
	if(pThis->uProc & DASENC_BOOL){
		const char* p = sValue;
		while(*p == ' ') ++p;            /* tolerate leading pad on read */
		uint8_t uVal;
		bool bFillGlyph = ((p[0]=='*')||(p[0]=='?')||(p[0]=='-')) && (p[1]=='\0');
		if((p[0] == '\0')||bFillGlyph){
			uVal = *((const uint8_t*)dasvt_fill(vtAry));
		}
		else{
			bool b;
			if(!dasstr_toBool(p, &b))
				return -1 * daserrf(DASERR_ENC,
					"Can not parse '%s' as a boolean value", sValue
				);
			uVal = b ? 1 : 0;
		}
		if(!DasAry_append(pThis->pAry, &uVal, 1))
			return -1 * DASERR_ARRAY;
		return DAS_OKAY;
	}

	int nRet = dasval_fromStr(sValue, vtAry, aValue, sizeof(DasTime));
	if(nRet != DAS_OKAY)
		return -1 * nRet;

	/* Simple conversion, either not a time, or stored as time structure */
	if((pThis->timeUnits == NULL)||(vtAry == DASVT_TIME)){
		
		DasAry_append(pThis->pAry, aValue, 1);
		return DAS_OKAY;
	}

	/* TT2000 time conversion */
	if(pThis->timeUnits == DASUNITS_TT2000){
		int64_t nTime = DasTime_toTt2k((DasTime*)aValue);

		if(vtAry != DASVT_LONG){
			if(vtAry == DASVT_DOUBLE){
				if(! pThis->bResLossWarn ){
					daslog_warnf(
						"Resolution loss detected while converting TT2000 values "
						"to %s.  Hint: Use the 'storage' attribute in your streams "
						"to fix this.", dasvt_name(vtAry)
					);
					pThis->bResLossWarn = true;
				}
				double rTime = (double)nTime;
				memcpy(&nTime, &rTime, 8);
			}
			else{
				return daserrf(DASERR_ENC,
					"Refusing to store TT2000 values in a %s", dasvt_name(vtAry)
				);
			}
		}
		
		DasAry_append(pThis->pAry, (const uint8_t*) &nTime, 1);
		return DAS_OKAY;
	}

	/* Any other time conversion */
	double rTime = DasTime_toPoint((DasTime*)aValue, pThis->timeUnits);
	if(vtAry != DASVT_DOUBLE){
		if(vtAry == DASVT_FLOAT){
			if(! pThis->bResLossWarn){
				daslog_warnf(
					"Resolution loss detected while converting %s values "
					"to %s.  Hint: Use the 'storage' attribute in you're streams "
					"to fix this.", DasUnits_toStr(pThis->timeUnits), dasvt_name(vtAry)
				);
				pThis->bResLossWarn = true;
			}
			float rTime2 = (float)rTime;
			DasAry_append(pThis->pAry, (const uint8_t*) &rTime2, 1);
			return DAS_OKAY;			
		}
		else{
			return daserrf(DASERR_ENC,"Refusing to store %s values in a %s", 
				DasUnits_toStr(pThis->timeUnits), dasvt_name(vtAry)
			);
		}
	}
	DasAry_append(pThis->pAry, (const uint8_t*) &rTime, 1);
	return DAS_OKAY;
}

/* Helper ***************************************************************** */

/* Returns the number of bytes read, or a negative error code */
static int _fixed_text_convert(
	DasCodec* pThis, const uint8_t* pBuf, int nSzEach, int nNumToRead
){
	const char* pRead = (const char*) pBuf;
	char* pWrite = NULL;
	int nRet;

	/* A field wider than the small-vector assumption spills to the codec's
	   overflow buffer (grown once, freed by fini_DasCodec). */
	char sValue[128] = {'\0'};
	char* pValue = sValue;
	size_t uValSz = 128;
	if(nSzEach > 127){
		uValSz = (size_t)nSzEach + 1;
		if(uValSz > pThis->uOverflow){
			if(pThis->pOverflow) free(pThis->pOverflow);
			pThis->uOverflow = uValSz * 2;
			pThis->pOverflow = (char*)calloc(pThis->uOverflow, sizeof(char));
			if(pThis->pOverflow == NULL){
				pThis->uOverflow = 0;
				return -1 * daserrf(DASERR_ENC,
					"Couldn't allocate a %d byte fixed text value buffer", nSzEach + 1
				);
			}
		}
		pValue = pThis->pOverflow;
	}

	int nBytesRead = 0;

	for(int i = 0; i < nNumToRead; ++i){
		memset(pValue, 0, uValSz);
		/* Copy in the non whitespace text */
		pWrite = pValue;
		for(int j = 0; j < nSzEach; ++j){
			if((*pRead != '\0')&&(!isspace(*pRead))){
				*pWrite = *pRead;
				++pWrite;
			}
			++pRead;
			++nBytesRead;
		}
		// Store fill or an actual value
		if(pValue[0] == '\0')
			DasAry_append(pThis->pAry, NULL, 1);
		else
			if((nRet = _convert_n_store_text(pThis, pValue)) != DAS_OKAY)
				return -1 * nRet;
	}

	return nBytesRead;
}

/* Helper's helper ******************************************************** */

static int _var_text_item_sz(
	const char* pBuf, int nBufLen, char cSep, bool bSpaceSep,
	const char* sRunTerms, int nRunTerms
){
	/* Break the value on a null, or a separator.
	   If the separator is null, then break on space characters.
	   Also break on any idxTerm run terminator (sRunTerms): a var-width value whose
	   run carries no trailing valTerm (e.g. "DROP OUT!") must stop at the idxTerm
	   ('!' in previous) and leave it for the ragged-run reader, not swallow it 
	   into the value. */
	int nSize = 0;
	while(nBufLen > 0){
		char c = *pBuf;
		if((c == cSep)||(c == '\0'))
			break;
		if(bSpaceSep && isspace((unsigned char)c))
			break;
		bool bRunTerm = false;
		for(int t = 0; t < nRunTerms; ++t){ if(c == sRunTerms[t]){ bRunTerm = true; break; } }
		if(bRunTerm)
			break;
		--nBufLen;
		++nSize;
		++pBuf;
	}
	return nSize;
}

/* Helper ***************************************************************** */

/* Returns bytes actually read, or negative error */
static int _var_text_read(
	DasCodec* pThis, const uint8_t* pBuf, int nBufLen, int nValsToRead, int* pValsDidRead
){
	/* Make into functions */
	if(pThis->vtBuf != DASVT_TEXT){
		return -1 * daserrf(DASERR_ENC, "Expected a text type for the external buffer");
	}

#ifndef NDEBUG
	das_vt vtAry = DasAry_vt( pThis->pAry );
#endif

	bool bParse = ((pThis->uProc & DASENC_PARSE) != 0);
	bool bSpaceSep = ((pThis->uProc & DASENC_EAT_SPACE) != 0);
	int nRet;
	char cSep = pThis->sSepSet[0];
	bool bTrim = ((pThis->uProc & DASENC_TRIM) != 0);

	/* Run (idxTerm) terminators live in sSepSet[1..]; a value also ends at any of
	   these, not just cSep -- see _var_text_item_sz. */
	const char* sRunTerms = pThis->sSepSet + 1;
	int nRunTerms = (pThis->nSep > 1) ? (pThis->nSep - 1) : 0;

	/* An explicit, non-space terminator (e.g. ';' from valTerm) makes empty values
	   meaningful: a leading terminator is an EMPTY item not padding to skip. */
	bool bExplicitTerm = (cSep != '\0') && (cSep != ' ') && !bSpaceSep;
	const char* pRead = (const char*)pBuf;
	int nLeft = nBufLen;

	char sValue[128] = {'\0'}; // small vector assumption, use pThis->pOverflow if needed
	char* pValue = NULL;
	
	int nValSz = 0;
	*pValsDidRead = 0;

	/* The value reading loop */
	while( (nLeft > 0)&&( (nValsToRead < 0) || (*pValsDidRead < nValsToRead) ) ){
		
   	/* 1. Eat any proceeding separators, shouldn't have to do this, but
   	      it's often needed if cSep = ' ' (aka space).  Skipped for an explicit
   	      terminator. There, a leading separator *is* the terminator of an EMPTY
   	      value, which must be read (step 2), not swallowed here.
      */
		if(!bExplicitTerm){
			while( (nLeft > 0)&&( *pRead == cSep||*pRead == '\0'||(bSpaceSep && isspace(*pRead)) ) ){
				++pRead;
				--nLeft;
				if(nLeft == 0)
					goto PARSE_DONE;
			}
		}

		/* 2. Get the size of the value */
		nValSz = _var_text_item_sz(pRead, nLeft, cSep, bSpaceSep, sRunTerms, nRunTerms);
		if(nValSz == 0){
			/* Padding mode: a zero-length item means nothing is left to read.
			   Explicit-terminator mode: a leading terminator is an EMPTY value --
			   fall through to store it (keeping the ragged array aligned) and
			   consume the one terminator below. */
			if(!(bExplicitTerm && (nLeft > 0) && (*pRead == cSep)))
				break;
		}

		/* Bound the item: reject a ridiculously large value (e.g. a malformed run
		   with no terminator) before it drives the overflow alloc below.  Also
		   guards the nValSz*2 below from signed-int overflow. */
		if(nValSz > DASENC_MAX_ITEM)
			return -1 * daserrf(DASERR_ENC,
				"Variable-length item of %d bytes exceeds the %d-byte maximum; large "
				"media must use a packet-level encoding, not a run item",
				nValSz, DASENC_MAX_ITEM
			);

		/* 3. Copy it over into or local area, or to the overflow */
		if(nValSz > 127){
			if(nValSz > pThis->uOverflow){
				if(pThis->pOverflow) free(pThis->pOverflow);
				pThis->uOverflow = nValSz*2;
				pThis->pOverflow = (char*)calloc(pThis->uOverflow, sizeof(char));
			}
			else{
				memset(pThis->pOverflow, 0, pThis->uOverflow); /* Just clear it */
			}
			pValue = pThis->pOverflow;
		}
		else{
			memset(sValue, 0, 128);
			pValue = sValue;
		}
		strncpy(pValue, pRead, nValSz);
		pRead += nValSz;
		nLeft -= nValSz;

		/* Every var-length value is followed by its terminator; consume it so the
		   cursor lands on the next field (or the packet edge).  Two forms:
		     - explicit separator: the single cSep byte;
		     - whitespace default (bSpaceSep, cSep=='\0'): a single whitespace byte.

		   Only ONE byte is eaten: any further whitespace is the next fixed field's
		   leading pad, or gets swept by the next value's leading-eat above.  

		   This is what lets a following fixed field start on its true first byte (the whole
		   reason the last var value's terminator must be eaten -- otherwise it slides
		   into that field and orphans the packet's final byte).  A strict stream always
		   carries this terminator; the codec stays permissive when it's absent (value
		   flush against the packet edge). */
		if(cSep && (nLeft > 0)&&(*pRead == cSep)){
			++pRead; --nLeft;
		}
		else if(bSpaceSep && (nLeft > 0)&&(isspace((unsigned char)*pRead))){
			++pRead; --nLeft;
		}

		/* 3b. Trim cosmetic pad (DASENC_TRIM): ltrim + rtrim in place.  Slide the start
		   past leading blanks and drop a NUL after the last non-blank. Internal spaces
		   are untouched (the value was bounded by valTerm/idxTerm/width, never by
		   whitespace). 

		   The bTrim=false path (<packet trim="false">) preserving surrounding pad was
		   verified once against a hand-edited ex35 on 2026-07-20; no standing example. */
		if(bTrim && (nValSz > 0)){
			int nStart = 0;
			while((nStart < nValSz) && isspace((unsigned char)pValue[nStart])) ++nStart;
			int nEnd = nValSz;
			while((nEnd > nStart) && isspace((unsigned char)pValue[nEnd-1])) --nEnd;
			pValue += nStart;
			nValSz = nEnd - nStart;
			pValue[nValSz] = '\0';
		}

		/* 4. Convert and save, or just save, with optional null and wrap */
		if(bParse){
			/* An empty value in a parsed (numeric) run is a missing item: a number
			   has no zero-length form, so it saved in the array as a fill VALUE.
			   The array's fill was set from the <packet> fill="..." attribute,
			   so DasAry_fill hands back the right bytes for the storage type.

			   (Contrast the string path below, where empty is stored as just an
			   immediate null '\0') 
			*/
			if(nValSz == 0){
				if(!DasAry_append(pThis->pAry, DasAry_fill(pThis->pAry), 1))
					return -1 * DASERR_ARRAY;
			}
			else if((nRet = _convert_n_store_text(pThis, pValue)) != DAS_OKAY)
				return -1 * nRet;
		}
		else{
			assert(vtAry == DASVT_UBYTE);

			/* Just assume it's a variable length text string.  nValSz may be 0 for
			   an empty value; the NULLTERM + markEnd below still record
			   a (zero-length) entry so the ragged array stays aligned. with the 
				overall dataset shape
			*/
			if((nValSz > 0)&&(!DasAry_append(pThis->pAry, (const uint8_t*) pValue, nValSz)))
				return -1 * DASERR_ARRAY;

			if(pThis->uProc & DASENC_NULLTERM){
				uint8_t uNull = 0;
				if(!DasAry_append(pThis->pAry, &uNull, 1))
					return -1 * DASERR_ARRAY;
			}

			if(pThis->uProc & DASENC_WRAP){
				DasAry_markEnd(pThis->pAry, DasAry_rank(pThis->pAry) - 1);
			}
		}

		/* 5. Record that a value was written */
		++(*pValsDidRead);
	}

PARSE_DONE:
	return nBufLen - nLeft;
}

/* Helper: read native-byte "blob" items ********************************** */

/* Each item is {N}<field>, self-delimiting, so a blob can sit anywhere in a packet
   (not just last).  N is ASCII decimal = the ON-WIRE field length; for blob the
   field is N raw bytes, for base64 it is the actual N chars that hold the encoded
   bytes, not the length of the bytes after decoding. 
   
   Decoded bytes go into the ragged ubyte array; similar to a semantic=string item
   but strings get a trailing NUL (DASENC_NULLTERM), general blobs do not.  Every 
   item closes its own inner ragged run with markEnd, which also rolls the record index. 
*/
static int _blob_read(
	DasCodec* pThis, const uint8_t* pBuf, int nBufLen, int nValsToRead, int* pValsDidRead
){
	const uint8_t* pRead = pBuf;
	int nLeft = nBufLen;
	bool bNullTerm = (pThis->uProc & DASENC_NULLTERM) != 0;
	bool bBase64   = (pThis->uProc & DASENC_BASE64) != 0;
	bool bText     = (pThis->uProc & DASENC_TEXT) != 0;
	bool bTrim     = (pThis->uProc & DASENC_TRIM) != 0;
	uint8_t uNull = 0;
	*pValsDidRead = 0;

	while( (nLeft > 0)&&( (nValsToRead < 0)||(*pValsDidRead < nValsToRead) ) ){

		/* 1. Parse the {N} length prefix */
		if(*pRead != '{')
			return -1 * daserrf(DASERR_ENC,
				"Expected '{' to open a {N} length prefix for array %s, got byte 0x%02X%s",
				DasAry_id(pThis->pAry), *pRead,
				bText ? " (utf8 values with no valTerm are length-prefixed)" : ""
			);

		const uint8_t* pBrace = memchr(pRead, '}', nLeft);
		if(pBrace == NULL)
			return -1 * daserrf(DASERR_ENC, "Unterminated {N} length prefix, no '}' in packet");

		long nItemLen = 0;
		for(const uint8_t* p = pRead + 1; p < pBrace; ++p){
			if((*p < '0')||(*p > '9'))
				return -1 * daserrf(DASERR_ENC,
					"Non-digit byte 0x%02X in {N} length prefix", *p
				);
			nItemLen = nItemLen*10 + (*p - '0');
			if(nItemLen > 0x7fffffff)  /* keep buffer math in int range */
				return -1 * daserrf(DASERR_ENC, "{N} item length overflows signed int range");
		}
		if(pBrace == (pRead + 1))
			return -1 * daserrf(DASERR_ENC, "Empty {N} length prefix '{}'");

		int nHdr = (int)(pBrace - pRead) + 1;  /* {N} width, braces included */
		pRead += nHdr; nLeft -= nHdr;

		/* 2. Pull the field.  blob: N raw bytes straight in.  base64: decode the
		   ascii chars to bytes using the reusable scratch buffer (works since 
		   decoded len is always less then < encoded len.
		   There are some re-mallocs, up to the last size, none after the dust settles. 
		*/
		if(nLeft < nItemLen)
			return -1 * daserrf(DASERR_ENC,
				"{N} item declares %ld field bytes but only %d remain in the packet", nItemLen, nLeft
			);
		if(bBase64){
			if((size_t)nItemLen > pThis->uOverflow){
				if(pThis->pOverflow) free(pThis->pOverflow);
				pThis->uOverflow = (size_t)nItemLen;   /* decoded is smaller, this fits */
				pThis->pOverflow = (char*)malloc(pThis->uOverflow);
				if(pThis->pOverflow == NULL){ pThis->uOverflow = 0; return -1 * DASERR_ARRAY; }
			}
			size_t uDec = 0;
			int nB64 = dasb64_decodeBuf(
				(const char*)pRead, (size_t)nItemLen,
				(unsigned char*)pThis->pOverflow, pThis->uOverflow, &uDec
			);
			if(nB64 != DAS_OKAY) return nB64;  /* already a negative das code */
			if((uDec > 0)&&(!DasAry_append(pThis->pAry, (const uint8_t*)pThis->pOverflow, uDec)))
				return -1 * DASERR_ARRAY;
		}
		else if(bText){
			/* A 0x00 would silently cut the string short for C consumers */
			if(memchr(pRead, '\0', (size_t)nItemLen) != NULL)
				return -1 * daserrf(DASERR_ENC,
					"utf8 value for array %s contains a 0x00 byte; use encoding=\"raw\" "
					"for values that can hold NULs", DasAry_id(pThis->pAry)
				);
			const uint8_t* pBeg = pRead;
			const uint8_t* pEnd = pRead + nItemLen;
			if(bTrim){
				while((pBeg < pEnd) && isspace(*pBeg)) ++pBeg;
				while((pEnd > pBeg) && isspace(*(pEnd - 1))) --pEnd;
			}
			if((pEnd > pBeg)&&(!DasAry_append(pThis->pAry, pBeg, (size_t)(pEnd - pBeg))))
				return -1 * DASERR_ARRAY;
		}
		else{
			if((nItemLen > 0)&&(!DasAry_append(pThis->pAry, pRead, (size_t)nItemLen)))
				return -1 * DASERR_ARRAY;
		}
		pRead += nItemLen; nLeft -= (int)nItemLen;

		/* 3. NUL-terminate a string target, then close the ragged inner run */
		if(bNullTerm){
			if(!DasAry_append(pThis->pAry, &uNull, 1))
				return -1 * DASERR_ARRAY;
		}
		DasAry_markEnd(pThis->pAry, DasAry_rank(pThis->pAry) - 1);

		++(*pValsDidRead);
	}

	return nBufLen - nLeft;
}

/* ************************************************************************* */
/* Main decoder */

/* The goal of this function is to read the expected number of values from
 * an upstream source */
int DasCodec_decode(
	DasCodec* pThis, const uint8_t* pBuf, int nBufLen, int nExpect, int* pValsRead
){
	assert(pThis->uProc & DASENC_VALID);

	if((pThis->uProc & DASENC_READER) == 0)
		return -1 * daserrf(DASERR_ENC, 
			"Codec is set to encode mode, call DasCodec_update() to change"
		);
	
	if(nExpect == 0) return nBufLen;  /* Successfully do nothing */
	if(nBufLen == 0) return 0;

	das_vt vtAry = DasAry_vt( pThis->pAry );  
	
	das_errcode nRet = DAS_OKAY;
	uint8_t uNull = 0;

	int nValsToRead = -1;  /* Becomes vals we did read before return */
	int nBytesRead = 0;    /* Used to get the return value */

	/* Know how many I want, know how big each one is (common das2 case) */
	if((pThis->nBufValSz > 0)&&(nExpect > 0)){
		/* nExpect comes from the stream. nExpect * nBufValSz could overflow an
		   int, use division. Every nValsToRead * nBufValSz below is bounded
		   by nBufLen. */
		if(nExpect > (nBufLen / pThis->nBufValSz)){
			return -1 * daserrf(DASERR_ENC, 
				"Remaining read bytes, %d, too small to supply %d %d byte values",
				nBufLen, nExpect, pThis->nBufValSz
			);
		}
		nValsToRead = nExpect;
	}
	/* Know how many I want, don't know how big each one is (voyager events list, or a
	   native-byte blob whose {N} length lives in the packet) */
	else if((pThis->nBufValSz < 1)&&(nExpect > 0)){
		nValsToRead = nExpect;
		assert(pThis->uProc & (DASENC_VARSZ|DASENC_ITEMLEN));
	}
	/* Know how big each one is, don't know how many I want (decompressed cassini waveforms) */
	else if((pThis->nBufValSz > 0)&&(nExpect < 0)){
		nValsToRead = nBufLen / pThis->nBufValSz;
		if(nBufLen < pThis->nBufValSz){
			return -1 * daserrf(DASERR_ENC,
				"Remaining read bytes, %d, are too small to supply a single %d byte value",
				nBufLen, pThis->nBufValSz
			);
		}
	}
	/* Don't know how big each one is, don't know how many I want (header value parsing,
	   or {N} items running to the packet edge) */
	else{
		assert(((pThis->uProc & (DASENC_TEXT|DASENC_VARSZ)) == (DASENC_TEXT|DASENC_VARSZ))
		       || (pThis->uProc & DASENC_ITEMLEN));
	}

	/* The BIG switch one case = one decoding method */
	uint8_t* pWrite = NULL;
	switch(pThis->uProc & DASENC_MAJ_MASK){

	/* Easy mode, external data and internal array have the same value type */
	case DASENC_READER:
		assert(pThis->nBufValSz == pThis->nAryValSz);
		assert(pThis->nBufValSz > 0);
		assert(nValsToRead > 0);

		if((pWrite = DasAry_append(pThis->pAry, pBuf, nValsToRead)) == NULL)
			return -1 * DASERR_ARRAY;
		
		nBytesRead = nValsToRead * (pThis->nBufValSz);
		break;


	/* Almost easy, only need to swap to get into internal storage */
	case DASENC_READER|DASENC_SWAP:
		assert(pThis->nBufValSz == pThis->nAryValSz);
		assert(nValsToRead > 0);
		assert(pThis->nBufValSz > 0);

		 /* Alloc space as fill, then write in swapped values */
		if((pWrite = DasAry_append(pThis->pAry, NULL, nValsToRead)) == NULL)
			return -1 * DASERR_ARRAY;

		if((nRet = _swap_read(pWrite, pBuf, nValsToRead, pThis->nBufValSz)) != DAS_OKAY)
			return -1 * nRet;

		nBytesRead = nValsToRead * (pThis->nBufValSz);
		break;


	/* Need to cast values up to a larger type for storage */
	case DASENC_READER|DASENC_CAST_UP:
		assert(nValsToRead > 0);
		assert(pThis->nBufValSz > 0);

		uint8_t* pWrite = NULL;
		if((pWrite = DasAry_append(pThis->pAry, NULL, nValsToRead)) == NULL)
			return -1 * DASERR_ARRAY;

		if((nRet = _cast_read(pWrite, pBuf, nValsToRead, vtAry, pThis->vtBuf)) != DAS_OKAY)
			return -1 * nRet;
		
		nBytesRead = nValsToRead * (pThis->nBufValSz);
		break;

	case DASENC_READER|DASENC_CAST_DOWN:
	case DASENC_READER|DASENC_CAST_DOWN|DASENC_SWAP:
		return daserrf(DASERR_ENC, "Downcasting to smaller types not supported on read");
		break;


	/* Biggest binary change, swap and cast to a larger type for storage */
	case DASENC_READER|DASENC_CAST_UP|DASENC_SWAP:
		assert(nValsToRead > 0);
		assert(pThis->nBufValSz > 0);

		if((pWrite = DasAry_append(pThis->pAry, NULL, nValsToRead)) == NULL)
			return -1 * DASERR_ARRAY;

		if((nRet = _swap_cast_read(pWrite, pBuf, nValsToRead, vtAry, pThis->vtBuf)) != DAS_OKAY)
			return -1 * nRet;
		
		nBytesRead = nValsToRead * (pThis->nBufValSz);
		break;


	/* Easy, just run in the text, don't markEnd */
	case DASENC_READER|DASENC_TEXT:
		assert(nValsToRead > 0);
		assert(pThis->nBufValSz > 0);
		/* Invariant: a fixed-width run-in never wraps.  A fixed-length string must
		   arrive with a FIXED internal char dim (set at array setup), so the array
		   auto-wraps each value and WRAP stays clear.  If this trips, the bug is
		   upstream (a fixed string wrongly given a ragged char dim), not here. */
		assert((pThis->uProc & DASENC_WRAP) == 0);

		if(pThis->uProc & DASENC_NULLTERM){
			/* Wire fields are nBufValSz bytes that may or may not have a terminator,
			   text streams won't have any. This is a C library, so we add our own
				to insure that strlen() and friends just work. So nBufValSz + 1 null
				bytes go into the array '\0' for each string */
			for(int i = 0; i < nValsToRead; ++i){
				DasAry_append(pThis->pAry, pBuf+((pThis->nBufValSz)*i), pThis->nBufValSz);
				DasAry_append(pThis->pAry, &uNull, 1);
			}
		}
		else{
			DasAry_append(pThis->pAry, pBuf, (pThis->nBufValSz)*nValsToRead);
		}
		
		nBytesRead = nValsToRead * (pThis->nBufValSz);
		break;


	/* Fixed length text to parse, then run in, also common in das2 */
	case DASENC_READER|DASENC_TEXT|DASENC_PARSE:
		assert(nValsToRead > 0);
		assert(pThis->nBufValSz > 0);

		nBytesRead = _fixed_text_convert(pThis, pBuf, pThis->nBufValSz, nValsToRead);
		if(nBytesRead < 0 )
			return nBytesRead;

		break;

	/* ************** End of Fixed Length Item Cases ********************* */

	/* Search for the end, run and data, markEnd if array is variable size */
	/* or search of the end, parse, then run in the data */
	case DASENC_READER|DASENC_TEXT|DASENC_VARSZ:
	case DASENC_READER|DASENC_TEXT|DASENC_PARSE|DASENC_VARSZ:	
		{
		int nValsDidRead = 0;
		nBytesRead = _var_text_read(pThis, pBuf, nBufLen, nValsToRead, &nValsDidRead);
		nValsToRead = nValsDidRead;
		}

		if(nBytesRead < 0 )
			return nBytesRead;
		break;

	/* Length-prefixed {N} items -- raw, base64-encoded or utf8 (NULLTERM and
	   BASE64 ride outside the major mask, TEXT is utf8.  Later on in the flow,
	   _blob_read branches on the flags). */
	case DASENC_READER|DASENC_ITEMLEN:
	case DASENC_READER|DASENC_TEXT|DASENC_ITEMLEN:
		{
		int nValsDidRead = 0;
		nBytesRead = _blob_read(pThis, pBuf, nBufLen, nValsToRead, &nValsDidRead);
		nValsToRead = nValsDidRead;
		}

		if(nBytesRead < 0 )
			return nBytesRead;
		break;

	/* Must have forgot one... */
	default:
		return -1 * daserrf(DASERR_ENC, ENCODER_SETUP_ERROR);
	}

	if(pValsRead)
		*pValsRead = nValsToRead;

	return nBufLen - nBytesRead;  /* Return number of unread bytes */
}


/* ************************************************************************* */
/* Main encoder */


/* Encode helper: Swap items before writing ******************************** */

/* TODO: Refactor via dasval_convert */

static das_errcode _swap_write(DasBuf* pBuf, const uint8_t* pSrc, size_t uVals, int nSzEa){
   /* Now swap and write */
	uint8_t uSwap[8];

	switch(nSzEa){
	case 2:
		for(size_t u = 0; u < (uVals*2); u += 2){
			uSwap[0] = pSrc[u+1];
			uSwap[1] = pSrc[u];
			DasBuf_write(pBuf, uSwap, 2);
		}
		break;
	case 4:
		for(size_t u = 0; u < (uVals*4); u += 4){
			uSwap[0] = pSrc[u+3];
			uSwap[1] = pSrc[u+2];
			uSwap[2] = pSrc[u+1];
			uSwap[3] = pSrc[u];
			DasBuf_write(pBuf, uSwap, 4);
		}
		break;
	case 8:
		for(size_t u = 0; u < (uVals*8); u += 8){
			uSwap[0] = pSrc[u+7];
			uSwap[1] = pSrc[u+6];
			uSwap[2] = pSrc[u+5];
			uSwap[3] = pSrc[u+4];
			uSwap[4] = pSrc[u+3];
			uSwap[5] = pSrc[u+2];
			uSwap[6] = pSrc[u+1];
			uSwap[7] = pSrc[u];
			DasBuf_write(pBuf, uSwap, 8);
		}
		break;
	default:
		return daserrf(DASERR_ENC, "Logic error");
	}
	return DAS_OKAY;
}

/* Encode helper: change widths with checks and swap *********************** */

static das_errcode _cast_swap_write(
	DasBuf* pBuf, const uint8_t* pSrc, size_t uVals, das_vt vtAry, 
	const uint8_t* pFillIn, das_vt vtBuf, const uint8_t* pFillOut
){

	uint64_t outval;
	uint64_t outswap;

	size_t   insize = dasvt_size(vtAry);
	size_t   outsize = dasvt_size(vtBuf);
	assert(outsize <= 8);

	uint8_t* pIn = NULL;
	uint8_t* pOut = NULL;

	int nRet;
	for(size_t u = 0; u < (uVals*insize); u += insize){

		nRet = dasval_convert(
			vtAry, pSrc + u,          pFillIn,
			vtBuf, (uint8_t*)(&outval), pFillOut,
			0
		);
		if(nRet != DAS_OKAY) return nRet;

		pIn = (uint8_t*)(&outval) + (outsize - 1);
		pOut = (uint8_t*)(&outswap);
		for(size_t v = 0; v < outsize; ++v){
			*pOut = *pIn;
			--pIn;
			++pOut;
		}

		nRet = DasBuf_write(pBuf, (uint8_t*)&outswap, outsize);
		if(nRet != DAS_OKAY) return nRet;
	}

	return DAS_OKAY;
}

/* Encode helper: change widths with checks ******************************** */

static das_errcode _cast_write(
	DasBuf* pBuf, const uint8_t* pSrc, size_t uVals, das_vt vtAry, 
	const uint8_t* pFillIn, das_vt vtBuf, const uint8_t* pFillOut
){

	uint64_t outval;
	size_t   insize  = dasvt_size(vtAry);
	size_t   outsize = dasvt_size(vtBuf);
	assert(outsize <= 8);
	
	int nRet;
	for(size_t u = 0; u < (uVals*insize); u += insize){

		nRet = dasval_convert(
			vtAry, pSrc + u,          pFillIn,
			vtBuf, (uint8_t*)(&outval), pFillOut,
			0
		);
		if(nRet != DAS_OKAY) return nRet;

		nRet = DasBuf_write(pBuf, (uint8_t*)&outval, outsize);
		if(nRet != DAS_OKAY) return nRet;
	}

	return DAS_OKAY;
}

/* Encode helper: Print as text ******************************************** */

/* This one has more presentation layer stuff the normal so that <values> blocks
   in headers look attractive */

static das_errcode _DasCodec_printItems(
	DasCodec* pThis, DasBuf* pBuf, const uint8_t* pItem0, int nToWrite, 
	uint32_t uFlags
){
	das_vt vt = DasAry_vt(pThis->pAry);
	size_t uSzEa    = DasAry_valSize(pThis->pAry);
	char cSep       = pThis->sSepSet[0];
	if(cSep == '\0') cSep = ' '; /* They didn't set one, pick a default */

	DasTime dt;

	int nRet = 0;
	if(pThis->sOutFmt[0] == '\0'){
		/* We add a separator after all ascii items, so use one less then
		   the allotted space for the format string */
		nRet = dasvt_fmt(
			vt, (pThis->sSemantic ? pThis->sSemantic : ""), (pThis->nBufValSz > 1) ? (pThis->nBufValSz -1) : - 1, pThis->sOutFmt,
			DASENC_FMT_SZ
		);
		if(nRet != DAS_OKAY)
			return nRet;
	}

	/* If the header flag is set wrap after 100 chars or so */
	int nRoughOutEa = 25;
	int nTmp = pThis->nBufValSz;
	switch(vt){
	case DASVT_UBYTE:  case DASVT_BYTE:  nRoughOutEa = (nTmp > 1 ) ? nTmp : 5; break;
	case DASVT_USHORT: case DASVT_SHORT: nRoughOutEa = (nTmp > 1 ) ? nTmp : 8; break;
	case DASVT_UINT:   case DASVT_INT:   nRoughOutEa = (nTmp > 1 ) ? nTmp :12; break;
	case DASVT_ULONG:  case DASVT_LONG:  nRoughOutEa = (nTmp > 1 ) ? nTmp :20; break;
	case DASVT_FLOAT:                nRoughOutEa = (nTmp > 1 ) ? nTmp :12; break; /* Assume that alot of these get trimmed */
	case DASVT_DOUBLE:               nRoughOutEa = (nTmp > 1 ) ? nTmp :15; break; 
	case DASVT_TIME:                 nRoughOutEa = (nTmp > 1 ) ? nTmp :24; break;
	default:                     nRoughOutEa = 25; break;
	}

	int nRowLen = 0;
	bool bInHdr = uFlags & DASENC_IN_HDR;

	/* A fixed width field holds one value plus its separator byte.  Values
	   are capped to that so one that doesn't fit is caught here instead of
	   running into the next field and mis-framing the packet. */
	int nMax = ((pThis->nBufValSz > 1) && !bInHdr) ? (pThis->nBufValSz - 1) : 0;
	int nOut = 0;   /* text length written, or -das_errcode */

/* DasBuf_printf returns 0 or a positive code, flipped to fit nOut */
#define _PRINT_VAL(...) \
	nOut = (nMax > 0) ? DasBuf_printfN(pBuf, nMax, __VA_ARGS__) \
	                  : -DasBuf_printf(pBuf, __VA_ARGS__)

	for(int i = 0; i < nToWrite; ++i){
		if(i > 0){ 
			if(bInHdr&&(nRowLen > 100)){
				if((cSep != ' ')&&(cSep != '\0'))
					if((nRet = DasBuf_write(pBuf, &cSep, 1)) != 0) return nRet;
				if((nRet = DasBuf_write(pBuf, "\n        ", 9)) != 0) return nRet;
				nRowLen = 0;
			}
			else{ 
				if((nRet = DasBuf_write(pBuf, &cSep, 1)) != 0) return nRet;
			}
		}
		else{ if(bInHdr && ((nRet = DasBuf_write(pBuf, "        ", 8)) != 0)) return nRet; }

		/* Boolean glyph map: stream creator's fill -> '*', zero -> 'F', else 'T'.
		   One byte wide; the loop's separator handling supplies the trailing pad. */
		if(pThis->uProc & DASENC_BOOL){
			uint8_t u = *((const uint8_t*)(pItem0 + i*uSzEa));
			char c = (u == *((const uint8_t*)dasvt_fill(vt))) ? '*' : ((u != 0) ? 'T' : 'F');
			if((nRet = DasBuf_write(pBuf, &c, 1)) != 0) return nRet;
			nRowLen += nRoughOutEa;
			continue;
		}

		switch(vt){
		case DASVT_UBYTE:  _PRINT_VAL(pThis->sOutFmt, *(pItem0 + i) ); break;
		case DASVT_BYTE:   _PRINT_VAL(pThis->sOutFmt, *((uint8_t*   )(pItem0 + i)) ); break;
		case DASVT_USHORT: _PRINT_VAL(pThis->sOutFmt, *((uint16_t*)(pItem0 + i*uSzEa)) ); break;
		case DASVT_SHORT:  _PRINT_VAL(pThis->sOutFmt,  *((int16_t*)(pItem0 + i*uSzEa)) ); break;
		case DASVT_UINT:   _PRINT_VAL(pThis->sOutFmt, *((uint32_t*)(pItem0 + i*uSzEa)) ); break;
		case DASVT_INT:    _PRINT_VAL(pThis->sOutFmt,  *((int32_t*)(pItem0 + i*uSzEa)) ); break;
		case DASVT_ULONG:  _PRINT_VAL(pThis->sOutFmt, *((uint64_t*)(pItem0 + i*uSzEa)) ); break;
		case DASVT_LONG:   _PRINT_VAL(pThis->sOutFmt,  *((int64_t*)(pItem0 + i*uSzEa)) ); break;
		case DASVT_FLOAT:
		case DASVT_DOUBLE:{
			/* A header is free XML text with no fixed column, so print reals with
			   %g: clean values come out short and readable instead of scientific,
			   and %g drops trailing zeros itself (no dasstr_trimReal needed).
			   Packet data keeps the width-fitted format the codec built so columns
			   stay aligned. */
			const char* sFmt = bInHdr ? ((vt == DASVT_FLOAT) ? "%.7g" : "%.15g")
			                          : pThis->sOutFmt;
			if(vt == DASVT_FLOAT)
				_PRINT_VAL(sFmt, (double) *((float*  )(pItem0 + i*uSzEa)));
			else
				_PRINT_VAL(sFmt, *((double*  )(pItem0 + i*uSzEa)));
			break;
		}

		case DASVT_TIME:
			dt = *((DasTime*)(pItem0 + i*uSzEa));
			/* why this works... extra arguments are ignored if format string doesn't mention them :-) */
			_PRINT_VAL(pThis->sOutFmt, dt.year, dt.month, dt.mday, dt.hour, dt.minute, dt.second);
			break;
		default:
			return daserrf(DASERR_ENC, "Guess I forgot about '%s'", dasvt_name(vt));
		}

		if(nOut < 0) return -nOut;
		if((nMax > 0) && (nOut > nMax))
			return daserrf(DASERR_ENC, "A value of array %s needs %d bytes as text, its "
				"field holds %d.  Stopping instead of writing a mis-framed packet.",
				DasAry_id(pThis->pAry), nOut, nMax
			);
		nRowLen += nRoughOutEa;
	}
#undef _PRINT_VAL

	/* Space to next thing */
	if(uFlags & DASENC_PKT_LAST)
		return DasBuf_write(pBuf, "\n", 1);
	return DasBuf_write(pBuf, &cSep, 1);
}

/* Main Encoder ************************************************************ */

/* The goal of this function is to emitt all data from continuous range of
 * indexes starting at a given point.  Examples of setting the start location:
 *
 * nDim=0, pAddr=NULL  as DAS_ADDR0 => Emitt the entire array
 *
 * nDim=1, pAddr={I}   as DAS_ADDR1(I) => Emit all data for one increment of the 
 *                                     highest index
 *
 * nDim=2, pAddr={I,J} as DAS_ADDR2(I,J) => Emit all data for one increment of the
 *                                     the next highest index.
 *
 * To write all data for an array set: nDim = 0, pAddr = NULL (aka use DAS_ADDR0 )
 *
 * @returns negative error code, or the number of values written
 */

/* Write one {N}<field> item.  For raw and utf8 the field is the bytes and N is the
   byte count. For base64 the field is the RFC 4648 encoding of those bytes and N
   is the length of the encoded field, not it's payload.  bNewline appends a '\n'
   inside the count, only for trimmed text where the reader strips it again. */
static das_errcode _blob_write_item(
	DasBuf* pBuf, const uint8_t* pRun, size_t uLen, bool bBase64, bool bNewline
){
	char sHdr[24];
	das_errcode nRet;

	if(bBase64){
		size_t uArm = 0;
		char* sArm = dasb64_encode(pRun, uLen, &uArm);
		if(sArm == NULL)
			return daserrf(DASERR_ENC, "base64 encode allocation failed");
		int nHdr = snprintf(sHdr, sizeof(sHdr), "{%zu}", uArm);
		if((nRet = DasBuf_write(pBuf, sHdr, nHdr)) == DAS_OKAY)
			nRet = DasBuf_write(pBuf, sArm, uArm);
		free(sArm);
		return nRet;
	}

	int nHdr = snprintf(sHdr, sizeof(sHdr), "{%zu}", bNewline ? uLen + 1 : uLen);
	if((nRet = DasBuf_write(pBuf, sHdr, nHdr)) != DAS_OKAY)
		return nRet;
	if((nRet = DasBuf_write(pBuf, pRun, uLen)) != DAS_OKAY)
		return nRet;
	return bNewline ? DasBuf_write(pBuf, "\n", 1) : DAS_OKAY;
}

int DasCodec_encode(
	DasCodec* pThis, DasBuf* pBuf, int nDim, ptrdiff_t* pAddr, int nExpect, uint32_t uFlags
){
	
	if((pThis->uProc & DASENC_READER) != 0)
		return -1 * daserrf(DASERR_ENC, 
			"Codec is set to decode mode, call DasCodec_update() to change"
		);

	das_errcode nRet    = DAS_OKAY;
	DasAry* pAry       = pThis->pAry;
	das_vt vtAry = DasAry_vt(pAry);
	
	ptrdiff_t nAvail = 0;  /* Total items, but for strings this is total bytes + nulls! */

	const uint8_t* pItem0 = DasAry_valsIn(pThis->pAry, vtAry, nDim, pAddr, &nAvail);
	if(nAvail < 0)
		return (int)nAvail;  /* already -errcode, the message is logged */
	
	if(nAvail > INT_MAX)
		return -1 * daserrf(DASERR_ENC, "too many values at index");
	int nAvailable = (int)nAvail;
	if(nAvailable == 0)
		return -1* daserrf(DASERR_ENC, "No values were available to write from array %s",
			DasAry_id(pAry)
		);

	int nSzEa = (int) DasAry_valSize(pAry);

	/* Make sure the available data = the write request if not var write */
	if((nExpect > 0)&&(nAvailable < nExpect)){
		if(nDim == 0){
			return -1 * daserrf(DASERR_ENC, 
				"Expected to write %d values for %s, but only %d were available in "
				"the array", nExpect, DasAry_id(pAry), nAvailable
			);
		}
		else{
			char sBuf[64] = {'\0'};
			return -1 * daserrf(DASERR_ENC, 
				"Expected to write %d values for %s, but only %d were available under "
				"index %s", nExpect, DasAry_id(pAry), nAvailable, 
				das_idx_prn(nDim, pAddr, 63, sBuf)
			);	
		}
	}
	
	/* Big switch to avoid decision making in loops.  Most of the items can
	   just be streamed to the output buffer without making decisions about
	   how to encode each item in a tight loop. */

	switch(pThis->uProc & DASENC_MAJ_MASK){

	/* Easy mode, internal and external data format match */
	case 0:
		assert(pThis->nBufValSz == nSzEa);
		assert(pThis->nBufValSz > 0);

		if( (nRet = DasBuf_write(pBuf, pItem0, nAvailable*nSzEa)) != DAS_OKAY)
			return -1 * nRet;
		return nAvailable;

	case DASENC_SWAP:
		assert(pThis->nBufValSz == nSzEa);
		assert(pThis->nBufValSz > 0);

		if((nRet = _swap_write(pBuf, pItem0, nAvailable, nSzEa)) != DAS_OKAY)
			return -1 * nRet;		
		return nAvailable;
		break;

	case DASENC_CAST_UP:   /* Were read WIDE, write NARROW */
	case DASENC_CAST_DOWN: /* Want even wider output */	
		assert(pThis->nBufValSz > 0);

		/* Name not a typo, the #defines are written from the encoding point of view */
		nRet = _cast_write(
			pBuf, pItem0, nAvailable, vtAry, DasAry_fill(pAry), pThis->vtBuf,
			dasvt_fill(pThis->vtBuf)
		);
		if(nRet != DAS_OKAY)
			return -1 * nRet;
		
		return nAvailable;
		break;

	case DASENC_CAST_UP|DASENC_SWAP:  /* Were read WIDE, write NARROW, opposite endian */
	case DASENC_CAST_DOWN|DASENC_SWAP: /* Want wider swapped output */

		assert(pThis->nBufValSz > 0);

		nRet = _cast_swap_write(
			pBuf, pItem0, nAvailable, vtAry, DasAry_fill(pAry), pThis->vtBuf,
			dasvt_fill(pThis->vtBuf)
		);
		if(nRet != DAS_OKAY)
			return -1 * nRet;
		
		return nAvailable;
		break;


	/* Text stored, text output. Easy, just run out in fixed lengths  */
	case DASENC_TEXT:
		assert(pThis->nBufValSz > 0);

		/* No wrapping usually means output is fixed size */
		assert((pThis->uProc & DASENC_WRAP) == 0);
		int nNulls = 0;
		if(pThis->uProc & DASENC_NULLTERM){

			/* The input must have been fixed length text strings so boundaries are
			   found by lengths in the header statement.  So it looks like we can 
			   just run strings out to the buffer value size, then skip the NULL and
			   do it again. */
			int iBeg = 0;
			while(iBeg < nAvailable){
				nRet = DasBuf_write(pBuf, pItem0 + iBeg, pThis->nBufValSz);
				++nNulls;
				iBeg += pThis->nBufValSz + 1; /* skip over the null */
				if(nRet != DAS_OKAY)
					break;
			}
		}
		else{
			nRet = DasBuf_write(pBuf, pItem0, nAvailable);
		}
		if(nRet != DAS_OKAY) return -1 * nRet;

		assert( ((nAvailable - nNulls) % pThis->nBufValSz) == 0);
		return (nAvailable - nNulls) / pThis->nBufValSz;
		break;


	/* Binary stored, text output, common in das2 */
	case DASENC_TEXT|DASENC_PARSE:
	case DASENC_TEXT|DASENC_PARSE|DASENC_VARSZ:

		/* Note, pThis->nBufValSz can be -1, triggers variable length output */
		
		nRet = _DasCodec_printItems(pThis, pBuf, pItem0, nAvailable, uFlags);
		if(nRet != DAS_OKAY)
			return -1* nRet;
		
		return nAvailable;
		break;

	/* variable width text output, can't avoid array geometry any longer,
	   use an iterator to stay sane */
	case DASENC_TEXT|DASENC_VARSZ:
		{
			char cSep = ' ';
			if(pThis->sSepSet[0] != '\0') cSep = pThis->sSepSet[0];

			/* These are text strings: one internal-rank-1 item per external
			   position.  The char index is internal and is NEVER iterated --
			   getCharsIn() pulls the whole run as one item.  AS_STRING storage
			   keeps a trailing NUL we must not emit; an ITEM_TERM codec needs
			   the value terminator written after each item so a reader can find
			   the boundary again. */
			bool bNullTerm = (pThis->uProc & DASENC_NULLTERM) != 0;
			bool bItemTerm = (pThis->nBufValSz == DASCODEC_ITEM_TERM);
			int  nAryRank  = DasAry_rank(pAry);
			ptrdiff_t nStrLen = 0;
			const char* sStr = NULL;

			/* If every external index is pinned by pAddr (the per-record DAS_ADDR1
			   write DasDs_encodeData uses) there's exactly one item to emit --
			   the external iterator range is empty, so handle it directly. */
			if(nDim >= (nAryRank - 1)){
				sStr = DasAry_charsIn(pAry, nAryRank - 1, pAddr, &nStrLen);
				if(nStrLen < 0)
					return (int)nStrLen;
				if(sStr == NULL)
					return -1 * daserrf(DASERR_ENC,
						"No text available to write from array %s", DasAry_id(pAry)
					);
				if(bNullTerm){
					const void* pNul = memchr(sStr, '\0', nStrLen);
					if(pNul != NULL) nStrLen = (const char*)pNul - sStr;
				}
				DasBuf_write(pBuf, sStr, nStrLen);
				if(bItemTerm) DasBuf_write(pBuf, &cSep, 1);
				return 1;
			}

			/* Otherwise walk the external indices, one item each.  pBeg is a full
			   starting POINT (iterator contract), and it must span the iterated dims
			   [nDim, nAryRank-2] -- a runtime count.  pAddr pins only the outer nDim
			   dims (DAS_ADDR1 gives one), so copy those into a zeroed full-width buffer;
			   the iterated dims then start at 0.  Passing the short pAddr directly
			   over-reads it (index[nDim..] from off the end -- the rank-3 encode bug). */
			ptrdiff_t aBeg[DASIDX_MAX] = {0};
			for(int k = 0; k < nDim; ++k) aBeg[k] = pAddr[k];

			DasAryIter iter;
			init_DasAryIter(
				&iter,
				pAry,
				nDim,    /* First index to iterate over */
				-2,      /* Last index to iterate over (-2 means nAryRank - 2) */
				aBeg,    /* Full starting location (pinned dims set, iterated dims 0) */
				NULL     /* No ending location, just exhaust the sub-space */
			);

			int nWrote = 0;
			size_t uRowChars = 0;
			for(; !iter.done; DasAryIter_next(&iter)){
				if((uRowChars > 0) && !bItemTerm){
					if(uRowChars > 80)
						DasBuf_write(pBuf, "\n", 1);
					else
						DasBuf_write(pBuf, &cSep, 1);
				}

				sStr = DasAry_charsIn(pAry, nAryRank - 1, iter.addr, &nStrLen);
				if(nStrLen < 0)
					return (int)nStrLen;
				if(bNullTerm){
					const void* pNul = memchr(sStr, '\0', nStrLen);
					if(pNul != NULL) nStrLen = (const char*)pNul - sStr;
				}
				DasBuf_write(pBuf, sStr, nStrLen);
				if(bItemTerm) DasBuf_write(pBuf, &cSep, 1);

				uRowChars += (size_t)nStrLen;
				++nWrote;
			}
			return nWrote;
		}
		break;

	/* Native-byte blob (and its base64 text cousin): {N} length-prefixed output --
	   the write mirror of _blob_read.  Same per-item ragged-run extraction as the
	   VARSZ text case above, but framed by an explicit length instead of a
	   terminator.  A string target keeps a trailing NUL in storage that is stripped
	   before output, like the text path.  _blob_write_item does the {N}<field>
	   framing, encoding the bytes in the base64 alphabet. */
	case DASENC_ITEMLEN:
	case DASENC_TEXT|DASENC_ITEMLEN:
		{
			bool bNullTerm = (pThis->uProc & DASENC_NULLTERM) != 0;
			bool bBase64   = (pThis->uProc & DASENC_BASE64) != 0;
			int  nAryRank  = DasAry_rank(pAry);

			/* End the packet's line like other text output; trim makes it free */
			uint32_t uLineEnd = DASENC_TEXT | DASENC_TRIM;
			bool bPktNewline = ((uFlags & DASENC_PKT_LAST) != 0)
			                   && ((pThis->uProc & uLineEnd) == uLineEnd);
			ptrdiff_t nLen = 0;
			const uint8_t* pRun = NULL;

			/* Single pinned item (the per-record DAS_ADDR1 write path) */
			if(nDim >= (nAryRank - 1)){
				pRun = DasAry_bytesIn(pAry, nAryRank - 1, pAddr, &nLen);
				if(nLen < 0)
					return (int)nLen;
				if(pRun == NULL)
					return -1 * daserrf(DASERR_ENC,
						"No bytes available to write from array %s", DasAry_id(pAry)
					);
				if(bNullTerm){
					const void* pNul = memchr(pRun, '\0', nLen);
					if(pNul != NULL) nLen = (const uint8_t*)pNul - pRun;
				}
				if((nRet = _blob_write_item(pBuf, pRun, nLen, bBase64, bPktNewline)) != DAS_OKAY)
					return -1 * nRet;
				return 1;
			}

			/* Otherwise walk the external indices, one item each.  Full starting POINT
			   for the iterator: copy the nDim pinned dims into a zeroed buffer (see the
			   text case above -- passing the short pAddr over-reads it at rank >= 3). */
			ptrdiff_t aBeg[DASIDX_MAX] = {0};
			for(int k = 0; k < nDim; ++k) aBeg[k] = pAddr[k];

			DasAryIter iter;
			init_DasAryIter(&iter, pAry, nDim, -2, aBeg, NULL);
			int nWrote = 0;
			while(!iter.done){
				pRun = DasAry_bytesIn(pAry, nAryRank - 1, iter.addr, &nLen);
				if(nLen < 0)
					return (int)nLen;
				if(bNullTerm){
					const void* pNul = memchr(pRun, '\0', nLen);
					if(pNul != NULL) nLen = (const uint8_t*)pNul - pRun;
				}
				DasAryIter_next(&iter);
				bool bNewline = bPktNewline && iter.done;  /* last item only */
				if((nRet = _blob_write_item(pBuf, pRun, nLen, bBase64, bNewline)) != DAS_OKAY)
					return -1 * nRet;
				++nWrote;
			}
			return nWrote;
		}
		break;

	default:
		break;
	}

	/* I must have forgot one ... */
	return -1 * daserrf(DASERR_ENC, ENCODER_SETUP_ERROR);
}

/* ************************************************************************* */
/* Terminator-bounded run output, the write mirror of DasCodec_decodeRuns */

/* Emit the run along index d: at the walk's inner-most (ragged) index the
   whole sub-slice goes to DasCodec_encode (values carry their own framing),
   above it one recursion per child element.  A fixed extent must hold exactly
   its declared count -- a partial parent (stream cut mid-record) is not
   encodable.  Each run then writes its declared terminator, so every boundary
   carries the full closing stack -- the canonical, non-collapsed form; an
   undecorated fixed extent has none and closes by count alone.  aAddr pins
   d indices and needs DASIDX_MAX slots. */
static int _encode_run_lvl(
	DasCodec* pThis, DasBuf* pBuf, ptrdiff_t* aAddr, int d, int dLast,
	const ptrdiff_t* aShape, const char* aTerm
){
	int nVals = 0;
	if(d == dLast){
		nVals = DasCodec_encode(pThis, pBuf, d, aAddr, -1, 0);
		if(nVals < 0)
			return nVals;
	}
	else{
		size_t uKids = DasAry_lengthIn(pThis->pAry, d, aAddr);
		if(uKids < 1)
			return -1 * daserrf(DASERR_ENC,
				"No sub-runs under index %d to encode for array %s", d,
				DasAry_id(pThis->pAry)
			);
		if((aShape[d] >= 0) && (uKids != (size_t)aShape[d]))
			return -1 * daserrf(DASERR_ENC,
				"Fixed extent at index %d of array %s holds %zu of %td sub-runs",
				d, DasAry_id(pThis->pAry), uKids, aShape[d]
			);
		for(size_t u = 0; u < uKids; ++u){
			aAddr[d] = (ptrdiff_t)u;
			int nSub = _encode_run_lvl(pThis, pBuf, aAddr, d + 1, dLast, aShape, aTerm);
			if(nSub < 0)
				return nSub;
			nVals += nSub;
		}
	}
	if(aTerm[d] != '\0'){
		das_errcode nRet = DasBuf_write(pBuf, aTerm + d, 1);
		if(nRet != DAS_OKAY)
			return -1 * nRet;
	}
	return nVals;
}

int DasCodec_encodeRuns(DasCodec* pThis, DasBuf* pBuf, ptrdiff_t iRec)
{
	if(!DasCodec_isText(pThis) || (pThis->nSep < 2))
		return -1 * daserrf(DASERR_ENC,
			"Codec for array %s carries no run terminators", DasAry_id(pThis->pAry)
		);

	ptrdiff_t aShape[DASIDX_MAX];
	char aTerm[DASIDX_MAX];
	int aTermIdx[DASIDX_MAX];
	int dLast = _run_walk_plan(pThis, aShape, aTerm, aTermIdx);
	if(dLast < 0)
		return dLast;

	ptrdiff_t aAddr[DASIDX_MAX] = {0};
	aAddr[0] = iRec;
	return _encode_run_lvl(pThis, pBuf, aAddr, 1, dLast, aShape, aTerm);
}
