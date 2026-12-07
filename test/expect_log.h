/** @file expect_log.h Quiet the log messages that negative checks provoke */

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
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
 * EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
 * MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS BE LIABLE FOR ANY CLAIM, DAMAGES OR
 * OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE,
 * ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR
 * OTHER DEALINGS IN THE SOFTWARE.
 */

/* A test that checks the library refuses bad input makes the library log
 * an error each time, and on a casual read of a build log those look like
 * failures.  These functions hold the warnings and errors logged while one
 * test case runs.  A case that passes prints one INFO line saying how many
 * were held; one that fails prints them all, after its own output, so
 * nothing needed to debug it is lost.  Messages below DASLOG_WARN pass
 * straight through, some tests report progress with daslog_info().
 *
 * Header only, so that every build of the single file test programs
 * (Linux.mak, Darwin.mak, windows.mak, CMake, emscripten) picks it up
 * without a source list change.  Include it after das3/core.h.
 *
 * Use, for a case function returning 0 on success:
 *
 *   ExpectLog cap;
 *   if((nRet = EXPECT_LOG_CASE(&cap, test_something(pArg))) != 0) return nRet;
 *
 * or around any stretch of code:
 *
 *   expect_log_begin(&cap);
 *   ...
 *   expect_log_end(&cap, "the stretch", nFailures);
 *
 * Not thread safe, one capture at a time, they share one message store.
 * Checking that each negative check fails with the expected message, rather
 * than that the case passes as a whole, is the natural next step; see
 * expect_log_saw().
 */

#ifndef _expect_log_h_
#define _expect_log_h_

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>

/* Held messages beyond this many are counted, not kept */
#define EXPECT_LOG_KEEP 64

typedef struct expect_log_item {
	int level;
	das_errcode errCode;
	int line;
	char sMsg[DASLOG_MSG_SZ];
	char sFile[128];   /* The DasLogMsg strings are only lent to the hook */
	char sFunc[64];
} ExpectLogItem;

/* Static, not in ExpectLog: it is about 75 KB, more than emscripten's
   default 64 KB stack, and only one capture runs at a time anyway */
static ExpectLogItem g_aExpectLogItem[EXPECT_LOG_KEEP];

typedef struct expect_log {
	DasLogHook prev;
	int nHeld;
	ExpectLogItem* aItem;
} ExpectLog;

/* The capture in progress.  If the library exits the program on an error
   (DASERRDISP_EXIT) while a capture is running, the atexit() function prints
   what was held, otherwise the very message that explains the exit is lost. */
static ExpectLog* g_pExpectLog = NULL;

static inline void _expect_log_print(const ExpectLog* pCap)
{
	int nKept = (pCap->nHeld < EXPECT_LOG_KEEP) ? pCap->nHeld : EXPECT_LOG_KEEP;
	for(int i = 0; i < nKept; ++i){
		const ExpectLogItem* pItem = pCap->aItem + i;
		DasLogMsg msg = {
			pItem->level, pItem->errCode, pItem->sMsg,
			pItem->sFile[0] ? pItem->sFile : NULL,
			pItem->sFunc[0] ? pItem->sFunc : NULL,
			pItem->line
		};
		daslog_stderr(&msg, NULL);
	}
	if(pCap->nHeld > nKept)
		fprintf(stderr, "INFO: %d more log messages were held, not kept\n",
			pCap->nHeld - nKept);
}

static inline void _expect_log_atexit(void)
{
	if(g_pExpectLog != NULL){
		fflush(stdout);
		_expect_log_print(g_pExpectLog);
	}
}

static inline void _expect_log_hold(const DasLogMsg* pMsg, void* pUser)
{
	ExpectLog* pCap = (ExpectLog*)pUser;
	if(pMsg->level < DASLOG_WARN){
		daslog_stderr(pMsg, NULL);
		return;
	}
	if(pCap->nHeld < EXPECT_LOG_KEEP){
		ExpectLogItem* pItem = pCap->aItem + pCap->nHeld;
		pItem->level   = pMsg->level;
		pItem->errCode = pMsg->errCode;
		pItem->line    = pMsg->line;
		snprintf(pItem->sMsg, sizeof(pItem->sMsg), "%s", pMsg->msg);
		snprintf(pItem->sFile, sizeof(pItem->sFile), "%s", pMsg->file ? pMsg->file : "");
		snprintf(pItem->sFunc, sizeof(pItem->sFunc), "%s", pMsg->func ? pMsg->func : "");
	}
	++(pCap->nHeld);
}

/** Start holding warnings and errors */
static inline void expect_log_begin(ExpectLog* pCap)
{
	static bool bRegistered = false;
	if(!bRegistered){
		atexit(_expect_log_atexit);
		bRegistered = true;
	}
	pCap->nHeld = 0;
	pCap->aItem = g_aExpectLogItem;
	DasLogHook hook = {_expect_log_hold, pCap};
	pCap->prev = daslog_setHook(&hook);
	g_pExpectLog = pCap;
}

/** Stop holding and report
 *
 * @param pCap  The capture given to expect_log_begin()
 * @param sName What ran, printed up to its first '(' so that the text of a
 *              call reads as the function's name
 * @param nFailed What the case returned, non-zero for a failure
 * @returns nFailed, so a call can sit where the case's return value went
 */
static inline int expect_log_end(ExpectLog* pCap, const char* sName, int nFailed)
{
	daslog_setHook(&(pCap->prev));
	g_pExpectLog = NULL;

	int nName = (int)strcspn(sName, "(");
	if(nFailed != 0){
		if(pCap->nHeld > 0){
			fflush(stdout);
			fprintf(stderr, "INFO: %.*s failed, the log messages it made follow\n",
				nName, sName);
			_expect_log_print(pCap);
		}
	}
	else if(pCap->nHeld > 0){
		printf("INFO: Negative tests in %.*s passed (%d log message%s held)\n",
			nName, sName, pCap->nHeld, (pCap->nHeld == 1) ? "" : "s");
	}
	return nFailed;
}

/** Was any held message one containing sPart?  For checks that want to see
 *  the right error, not just an error.  Only the first EXPECT_LOG_KEEP are
 *  searched. */
static inline bool expect_log_saw(const ExpectLog* pCap, const char* sPart)
{
	int nKept = (pCap->nHeld < EXPECT_LOG_KEEP) ? pCap->nHeld : EXPECT_LOG_KEEP;
	for(int i = 0; i < nKept; ++i)
		if(strstr(pCap->aItem[i].sMsg, sPart) != NULL) return true;
	return false;
}

/* Run one case expression under a capture, the value is the case's return.
   The comma operator puts expect_log_begin() before the case runs. */
#define EXPECT_LOG_CASE(pCap, call) \
	(expect_log_begin(pCap), expect_log_end((pCap), #call, (call)))

#endif /* _expect_log_h_ */
