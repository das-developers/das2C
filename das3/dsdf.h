/* Copyright (C) 2015-2017 Chris Piker <chris-piker@uiowa.edu>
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


/** @file dsdf.h Utilities for parsing DSDF files into descriptor objects. */

#ifndef _dsdf_h_
#define _dsdf_h_

#include <das3/desc.h>

#ifdef __cplusplus
extern "C" {
#endif



/** Parse a DSDF file into a descriptor object.
 *
 * This DSDF parser supports IDL continuation characters, which are '$' 
 * immediately followed by a newline (\n).  The total line buffer across all
 * continuation lines is 22499 bytes long.
 *
 * @param sFileName - The DSDF file to open and parse
 *
 * @returns an Descriptor object allocated on the heap, or NULL if there
 *          was a parsing error.  Free it with del_DasDesc().
 */
DAS_API DasDesc* new_DasDesc_dsdf(const char* sFileName);


/** Parse a DSDF value as an array of doubles
 *
 * Most array values are plain lists of numbers, with or without IDL's
 * brackets and commas:
 * @code
 *   y_coordinate = [10.0, 17.8, 31.6, 56.2, 100.0]
 * @endcode
 *
 * Das1 DSDFs often wrote y_coordinate as an IDL expression instead, which the
 * das1 servers ran through IDL.  The expressions known are arithmetic on
 * findgen(N), the floats 0 to N-1, and are evaluated here without IDL:
 * @code
 *   y_coordinate = findgen(1025) / (2048.0 * 140.e-3)
 *   y_coordinate = [ 3.6 * ( (4.5^(1.0/32))^(0.5 + findgen(96)) ) ]
 * @endcode
 * Numbers, findgen(), + - * / ^, unary signs, parentheses and an outer pair
 * of brackets are understood, with IDL's operator precedence.  The arithmetic
 * is single precision, as IDL's findgen() is, so the values match what the
 * das1 servers sent.  Anything else fails with an error naming the text.
 *
 * @param[in] sValue The DSDF value to parse
 * @param[out] pLen Receives the length of the returned array, 0 on failure
 *
 * @return An array of doubles allocated on the heap, free it with free(),
 *         or NULL if the value could not be parsed.
 */
DAS_API double* dasdsdf_newDoubles(const char* sValue, size_t* pLen); 



/** Normalize a general reader command line parameter set. 
 *
 * The normalization rules are as follows:
 *
 * 0. If the raw parameter string is NULL or empty the string '_noparam'
 *    is copied into the norm-param buffer and the function returns.
 *
 * 1. The params are broken on whitespace into a set of ordered tokens.
 * 
 * 2. If the token starts with a '-' and the next token doe snot start
 *    with a '-' then the two tokens are merged with a '-' separator.
 *
 * 3. All tokens are sorted alphabetically and then merged via '_'
 *    separators.
 *
 * @param[in] sRawParam - The parameter string to normalize
 * @param[out] sNormParam - A buffer to hold the normalized parameter string
 * @param[in] uNormLen - The length of the sNormParam buffer
 *
 * @return A pointer to sNormParam which will contain a null terminated
 *         string if not NULL and uLen is at least 2
 *
 */
DAS_API char* dasdsdf_normParam(
	const char* sRawParam, char* sNormParam, size_t uNormLen
);


#ifdef __cplusplus
}
#endif

#endif /* _dsdf_h_ */
