/** @file TestThreads.c Library calls made from several threads at once */

/* Author: Chris Piker <chris-piker@uiowa.edu>
 *
 * This file is intended to demonstrate an interface.  This is free
 * and unencumbered software released into the public domain
 *
 * Anyone is free to copy, modify, publish, use, compile, sell, or
 * distribute this file, either in source code form or as a compiled
 * binary, for any purpose, commercial or non-commercial, and by any
 * means.
 *
 * In jurisdictions that recognize copyright laws, the author or authors
 * of this file dedicate any and all copyright interest in this file to
 * the public domain. We make this dedication for the benefit of the
 * public at large and to the detriment of our heirs and successors. We
 * intend this dedication to be an overt act of relinquishment in
 * perpetuity of all present and future rights to this file under
 * copyright law.
 *
 * THIS FILE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
 * EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
 * MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 *
 * For more information, please refer to <http://unlicense.org/>
 */

/* Each check runs the same call in several threads, each thread with its own
 * input, and compares every result to one made before the threads started.
 * A race shows up as a wrong result some of the time, so a pass here is a
 * spot check, not a proof. */

#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <pthread.h>

#include <das3/core.h>

#define NTHREADS 4
#define NREPS    50000

/* ************************************************************************* */
/* Time string parsing.  The parser used strtok(), which keeps its place in
 * a static, so one thread could carry on tokenizing another's string.  The
 * strings differ in token count and layout so that a mix-up is wrong. */

static const char* g_aTimeStr[NTHREADS] = {
	"2017-01-01T00:00:00.400", "2008-223T09:07:29.969",
	"1999 Feb 3 12:30:15", "2025-10-01T23:59:59.021"
};
static DasTime g_aTimeRef[NTHREADS];
static int g_aTimeBad[NTHREADS];

static void* _parseTimes(void* pArg)
{
	int i = (int)(intptr_t)pArg;
	DasTime dt;
	for(int n = 0; n < NREPS; ++n){
		if(!DasTime_fromStr(&dt, g_aTimeStr[i]) ||
		   (memcmp(&dt, g_aTimeRef + i, sizeof(DasTime)) != 0))
			++(g_aTimeBad[i]);
	}
	return NULL;
}

static int test_timeParse(void)
{
	for(int i = 0; i < NTHREADS; ++i){
		if(!DasTime_fromStr(g_aTimeRef + i, g_aTimeStr[i])){
			printf("ERROR: Can't parse '%s' at all\n", g_aTimeStr[i]);
			return 1;
		}
	}

	pthread_t aThread[NTHREADS];
	for(int i = 0; i < NTHREADS; ++i){
		if(pthread_create(aThread + i, NULL, _parseTimes, (void*)(intptr_t)i) != 0){
			printf("ERROR: Can't start thread %d\n", i);
			return 1;
		}
	}
	for(int i = 0; i < NTHREADS; ++i) pthread_join(aThread[i], NULL);

	int nBad = 0;
	for(int i = 0; i < NTHREADS; ++i) nBad += g_aTimeBad[i];
	if(nBad > 0){
		printf("ERROR: %d of %d time parses in %d threads were wrong\n",
			nBad, NTHREADS*NREPS, NTHREADS);
		return 1;
	}
	printf("INFO: %d time parses in %d threads, all right\n", NTHREADS*NREPS, NTHREADS);
	return 0;
}

/* ************************************************************************* */
int main(int argc, char** argv)
{
	daslib_init(argv[0], DASERRDISP_RET, DASLOG_WARN, NULL);

	int nFail = 0;
	nFail += test_timeParse();

	if(nFail > 0){
		printf("ERROR: %d threading check(s) failed\n", nFail);
		return 13;
	}
	printf("INFO: All threading checks passed\n");
	return 0;
}
