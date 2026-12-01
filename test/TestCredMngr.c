/* Test saving and reading authentication keys */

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

#define _POSIX_C_SOURCE 200112L

#include <stdio.h>
#include <string.h>
#include <time.h>

#ifndef _WIN32
#include <sys/stat.h>
#define DSEP "/"
#else
#define DSEP "\\"
#endif

#include <das3/core.h>
#include <das3/creds.h>
#include <das3/creds_p.h>   /* tests link the static archive, so they may */

static int g_nFails = 0;

#define FAIL(...) do{ printf("ERROR: "); printf(__VA_ARGS__); printf("\n"); ++g_nFails; }while(0)

/* A das2 URL and a das3 one on the same server, and one on another port */
static const char* g_sEndPt1 = "https://rogers.place/das/server?server=dataset&dataset=Trolly/TrackCurrent";
static const char* g_sEndPt2 = "https://Rogers.Place:443/das/server/source/trolly/trackcurrent/flex";
static const char* g_sEndPt3 = "https://rogers.place:8443/das/server/source/trolly/trackcurrent/flex";
static const char* g_sRealm = "Neighborhood of Make-Believe";
static const char* g_sRealm2 = "Land of Make-Believe";
static const char* g_sHashExpect = "ZHJqZmV2ZXI6cmVhbGx5fjRkaXNjbw==";  /* drjfever:really~4disco */

/* ************************************************************************* */
/* Helpers */

/* Whole small file as a string, "" if it can't be read */
static const char* slurp(const char* sFile)
{
	static char sBuf[16384];
	size_t uRead = 0;
	FILE* pIn = fopen(sFile, "rb");
	if(pIn){ uRead = fread(sBuf, 1, sizeof(sBuf) - 1, pIn); fclose(pIn); }
	sBuf[uRead] = '\0';
	return sBuf;
}

static void writeFile(const char* sFile, const char* sText, int nMode)
{
	FILE* pOut = fopen(sFile, "wb");
	fputs(sText, pOut);
	fclose(pOut);
#ifndef _WIN32
	chmod(sFile, nMode);
#else
	(void)nMode;
#endif
}

static void syncName(const char* sFile, char* sSync, size_t uSync)
{
	snprintf(sSync, uSync, "%s.sync", sFile);
}

/* A key file and the sync file beside it */
static void removeStore(const char* sFile)
{
	char sSync[264];
	syncName(sFile, sSync, sizeof(sSync));
	remove(sFile);
	remove(sSync);
}

static void expectSecret(const DasCredMgr* pMgr, int16_t nCred, const char* sExpect,
	const char* sWhat
){
	char sBuf[DASCRED_SECRET_SZ];
	int nLen = DasCredMgr_secret(pMgr, nCred, sBuf, sizeof(sBuf));
	if((nLen != (int)strlen(sExpect)) || (strcmp(sBuf, sExpect) != 0))
		FAIL("%s: secret is '%s' (%d), expected '%s'", sWhat, sBuf, nLen, sExpect);
}

/* The ID of the credential getCred finds, or the negative return */
static int16_t findCred(const DasCredMgr* pMgr, const char* sServer,
	const char* sRealm, bool bValid, DasCred* pOut
){
	DasCred cred;
	if(pOut == NULL){
		init_DasCred(&cred, NULL, 0, NULL, 0);
		pOut = &cred;
	}
	int nRet = DasCredMgr_findCred(pMgr, sServer, sRealm, bValid, pOut);
	return (nRet == DAS_OKAY) ? pOut->id : (int16_t)nRet;
}

typedef struct prompt_ctx { int nCalls; char sServer[128]; char sUrl[256]; } prompt_ctx;

static bool testPrompt(
	void* pUser, const char* sServer, const char* sRealm, const char* sUrl,
	const char* sMessage, char* sUser, size_t uUserSz, char* sPass, size_t uPassSz
){
	(void)sRealm; (void)sMessage;
	prompt_ctx* pCtx = (prompt_ctx*)pUser;
	pCtx->nCalls += 1;
	snprintf(pCtx->sServer, sizeof(pCtx->sServer), "%s", sServer ? sServer : "(null)");
	snprintf(pCtx->sUrl, sizeof(pCtx->sUrl), "%s", sUrl ? sUrl : "(null)");
	snprintf(sUser, uUserSz, "someuser");
	snprintf(sPass, uPassSz, "password1");
	return true;
}

/* ************************************************************************* */
/* Save, load, and the key file's form */

static void test_roundTrip(const char* sDir)
{
	char sFile[256];
	snprintf(sFile, sizeof(sFile), "%s" DSEP "cred_test.txt", sDir);
	removeStore(sFile);

	DasCredMgr* pMgr = new_DasCredMgr();
	if(DasCredMgr_store(pMgr)[0] != '\0') FAIL("A new manager has a store");
	if(DasCredMgr_prompt(pMgr, NULL) != NULL) FAIL("A new manager has a prompt");

	DasCredMgr_setStore(pMgr, sFile);
	char sDesc[300];
	snprintf(sDesc, sizeof(sDesc), "file:%s", sFile);
	if(strcmp(DasCredMgr_store(pMgr), sDesc) != 0)
		FAIL("Store is '%s', expected '%s'", DasCredMgr_store(pMgr), sDesc);

	if(DasCredMgr_load(pMgr) != 0) FAIL("Loading a missing key file is not 0");

	/* Two URLs on one server and realm are one record, however they are
	   spelled.  Another realm or another port is another record. */
	int16_t n1 = DasCredMgr_addCred(pMgr, g_sEndPt1, g_sRealm);
	int16_t n2 = DasCredMgr_addCred(pMgr, g_sEndPt1, g_sRealm2);
	int16_t n3 = DasCredMgr_addCred(pMgr, g_sEndPt3, g_sRealm);
	if((n1 < 1)||(n2 < 1)||(n3 < 1)||(n1 == n2)||(n1 == n3)||(n2 == n3))
		FAIL("Bad IDs %d, %d, %d", n1, n2, n3);
	if(DasCredMgr_addCred(pMgr, g_sEndPt2, g_sRealm) != n1)
		FAIL("Two URLs on one server and realm made two records");
	if(DasCredMgr_addCred(pMgr, "not a url", g_sRealm) != -1)
		FAIL("A server that is not a URL was taken");

	DasCredMgr_setUserPass(pMgr, n1, "drjfever", "really~4disco");
	DasCredMgr_setUserPass(pMgr, n2, "drjfever", "really~4disco");
	DasCredMgr_setSecret(pMgr, n3, DASAUTH_BEARER, "a.token", NULL);

	if(DasCredMgr_save(pMgr) != 3) FAIL("Save did not write 3 credentials");
	del_DasCredMgr(pMgr);

	char sSync[264];
	syncName(sFile, sSync, sizeof(sSync));
	if(!dasfs_isFile(sSync)) FAIL("No sync file '%s' beside the key file", sSync);

#ifndef _WIN32
	struct stat st;
	if((stat(sFile, &st) != 0)||((st.st_mode & 0777) != 0600))
		FAIL("Key file mode is %o, expected 600", (unsigned)(st.st_mode & 0777));
#endif
	if(strstr(slurp(sFile), "https://rogers.place|Neighborhood of Make-Believe|basic|"
	          "[000000]ZHJqZmV2ZXI6cmVhbGx5fjRkaXNjbw==\n") == NULL)
		FAIL("Unexpected key file line:\n%s", slurp(sFile));
	if(strstr(slurp(sFile), "https://rogers.place:8443|Neighborhood of Make-Believe|"
	          "bearer|[000000]a.token\n") == NULL)
		FAIL("Unexpected key file line for the other port:\n%s", slurp(sFile));

	pMgr = new_DasCredMgr();
	DasCredMgr_setStore(pMgr, sFile);
	if(DasCredMgr_load(pMgr) != 3) FAIL("Load did not find 3 credentials");

	char sServer[DASCRED_SRV_SZ], sRealm[DASCRED_REALM_SZ];
	DasCred cred;
	init_DasCred(&cred, sServer, sizeof(sServer), sRealm, sizeof(sRealm));

	int16_t nCred = findCred(pMgr, g_sEndPt2, g_sRealm, true, &cred);
	if(nCred < 1) FAIL("No match for the das3 endpoint");
	else{
		expectSecret(pMgr, nCred, g_sHashExpect, "das3 endpoint");
		if((cred.scheme != DASAUTH_BASIC)||(cred.flags != 0)||
		   !DasDatum_isNull(&cred.expires))
			FAIL("das3 endpoint record has the wrong scheme, flags or expiration");
		if(strcmp(sServer, "https://rogers.place") != 0)
			FAIL("Server copied out as '%s'", sServer);
		if(strcmp(sRealm, g_sRealm) != 0) FAIL("Realm copied out as '%s'", sRealm);
	}

	if(findCred(pMgr, g_sEndPt1, g_sRealm, true, NULL) != nCred)
		FAIL("The das2 URL on the same server did not find the same record");
	if(findCred(pMgr, g_sEndPt3, g_sRealm, true, NULL) == nCred)
		FAIL("Another port found the same record");

	/* The secret's length can be asked first */
	if(DasCredMgr_secret(pMgr, nCred, NULL, 0) != (int)strlen(g_sHashExpect))
		FAIL("Length query for the secret is wrong");

	/* Short buffers say so */
	char sTiny[8];
	init_DasCred(&cred, sTiny, sizeof(sTiny), NULL, 0);
	if(DasCredMgr_findCred(pMgr, g_sEndPt1, g_sRealm, true, &cred) != DASCRED_SHORT)
		FAIL("An 8 byte server buffer is not short");
	if(strcmp(sTiny, "https:/") != 0) FAIL("Short copy is '%s'", sTiny);

	del_DasCredMgr(pMgr);
	removeStore(sFile);
}

static void test_oddLines(const char* sDir)
{
	char sFile[256];
	snprintf(sFile, sizeof(sFile), "%s" DSEP "cred_test2.txt", sDir);

	const char* sText =
		"# Some random text because we think this is a commentable file\n"
		"# Now a totally bogus credential line\n"
		"||||\n"
		"# Something realistic, but wrong\n"
		"\t\tsomeserver\t | some realm | | | | bad hash\n"
		"# Something useful, but with a key this version doesn't know\n"
		"https://a.bad.one | Casey's Place | basic | ID=kitchen | d2Fua2E6d2Fua2E=\n"
		"# From before 3.0.9: the word scheme, and a source URL for the server\n"
		"https://an.old.one/das/server/source/a/b/flex | Casey's Place | scheme | basic | [000000]d2Fua2E6d2Fua2E=\n"
		"https://an.old.one/das/server | Casey's Place | dataset | kitchen | scheme | basic | d2Fua2E6d2Fua2E=\n"
		"# The new layout, but for less than a whole server\n"
		"https://a.narrow.one/das/server | Casey's Place | basic | d2Fua2E6d2Fua2E=\n"
		"# News we can use, the secret pasted in without its flag prefix, the\n"
		"# server written loosely\n"
		"HTTPS://A.Good.One:8080 | \tCasey's Place\t | basic | d2Fua2E6d2Fua2E=\r\n";

	DasCredMgr* pMgr = new_DasCredMgr();
	DasCredMgr_setStore(pMgr, sFile);

	/* Quiet the warnings and errors these lines are meant to cause */
	int nOldLvl = daslog_setLevel(DASLOG_CRITICAL);

#ifndef _WIN32
	writeFile(sFile, sText, 0644);
	if(DasCredMgr_load(pMgr) != -1) FAIL("A key file others can read was loaded");
#endif
	writeFile(sFile, sText, 0600);
	int nLoaded = DasCredMgr_load(pMgr);

	daslog_setLevel(nOldLvl);

	if(nLoaded != 1) FAIL("Loaded %d credentials, expected 1", nLoaded);

	int16_t nCred = findCred(pMgr, "https://a.good.one:8080/test/server",
	                         "Casey's Place", true, NULL);
	if(nCred < 1) FAIL("No match for the good line");
	else expectSecret(pMgr, nCred, "d2Fua2E6d2Fua2E=", "good line");

	if(findCred(pMgr, "https://a.bad.one", "Casey's Place", false, NULL) > 0)
		FAIL("A line with an unknown key was used");
	if(findCred(pMgr, "https://an.old.one", "Casey's Place", false, NULL) > 0)
		FAIL("A line from before 3.0.9 was used");
	if(findCred(pMgr, "https://a.narrow.one", "Casey's Place", false, NULL) > 0)
		FAIL("A line whose server has a path was used");

	/* Saving keeps lines it didn't use and gives the pasted one its prefix */
	nOldLvl = daslog_setLevel(DASLOG_CRITICAL);
	int nSaved = DasCredMgr_save(pMgr);
	daslog_setLevel(nOldLvl);
	if(nSaved != 1) FAIL("Saved %d credentials, expected 1", nSaved);

	const char* sOut = slurp(sFile);
	if(strstr(sOut, "# Some random text because") == NULL) FAIL("Comment dropped on save");
	if(strstr(sOut, "| ID=kitchen |") == NULL) FAIL("Unknown key line dropped on save");
	if(strstr(sOut, "| dataset | kitchen | scheme | basic |") == NULL)
		FAIL("A line from before 3.0.9 was dropped on save");
	if(strstr(sOut, "https://a.narrow.one/das/server |") == NULL)
		FAIL("A line whose server has a path was dropped on save");
	if(strstr(sOut, "https://a.good.one:8080|Casey's Place|basic|[000000]d2Fua2E6d2Fua2E=") == NULL)
		FAIL("Pasted secret not given its prefix on save:\n%s", sOut);

	del_DasCredMgr(pMgr);
	removeStore(sFile);
}

/* Two managers sharing one key file keep each other's changes */
static void test_merge(const char* sDir)
{
	char sFile[256];
	snprintf(sFile, sizeof(sFile), "%s" DSEP "cred_test3.txt", sDir);
	removeStore(sFile);

	DasCredMgr* pA = new_DasCredMgr();
	DasCredMgr_setStore(pA, sFile);
	int16_t nA1 = DasCredMgr_addCred(pA, "https://one.example/a", "R");
	int16_t nA2 = DasCredMgr_addCred(pA, "https://two.example/a", "R");
	DasCredMgr_setSecret(pA, nA1, DASAUTH_BEARER, "token.one", NULL);
	DasCredMgr_setSecret(pA, nA2, DASAUTH_BEARER, "token.two", NULL);
	DasCredMgr_save(pA);

	DasCredMgr* pB = new_DasCredMgr();
	DasCredMgr_setStore(pB, sFile);
	DasCredMgr_load(pB);
	int16_t nB3 = DasCredMgr_addCred(pB, "https://three.example/b", "R");
	DasCredMgr_setSecret(pB, nB3, DASAUTH_BEARER, "token.three", NULL);
	DasCredMgr_save(pB);

	/* A removes one and saves; B's addition must survive */
	if(DasCredMgr_rmCred(pA, nA2) != DAS_OKAY) FAIL("removeCred failed");
	if(DasCredMgr_secret(pA, nA2, NULL, 0) != DASCRED_NONE)
		FAIL("A removed credential still has a secret");
	if(DasCredMgr_numCreds(pA) != 1) FAIL("numCreds after a removal is not 1");
	if(DasCredMgr_save(pA) != 2) FAIL("Merged save did not write 2 credentials");

	const char* sOut = slurp(sFile);
	if(strstr(sOut, "token.three") == NULL) FAIL("Another process's credential was lost");
	if(strstr(sOut, "token.two") != NULL) FAIL("A removed credential was saved");
	if(findCred(pA, "https://three.example/b", "R", true, NULL) < 1)
		FAIL("Save did not take in the other process's credential");

	/* Load in B does not bring back what A removed, and IDs aren't reused */
	DasCredMgr_load(pB);
	if(findCred(pB, "https://two.example/a", "R", false, NULL) > 0)
		FAIL("B still has the credential A removed and saved");
	int16_t nNew = DasCredMgr_addCred(pA, "https://two.example/a", "R");
	if((nNew < 1)||(nNew == nA2)) FAIL("Re-adding reused ID %d", nNew);

	/* Listing walks every live credential */
	DasCred cred;
	init_DasCred(&cred, NULL, 0, NULL, 0);
	int nListed = 0;
	for(int i = 0; i < DasCredMgr_numCreds(pA); ++i)
		if(DasCredMgr_credAt(pA, i, &cred) == DAS_OKAY) ++nListed;
	if(nListed != 3) FAIL("Listed %d credentials, expected 3", nListed);
	if(DasCredMgr_credAt(pA, nListed, &cred) != DASCRED_NONE)
		FAIL("Listing past the end is not DASCRED_NONE");

	del_DasCredMgr(pA);
	del_DasCredMgr(pB);
	removeStore(sFile);
}

/* ************************************************************************* */
/* Matching, rejection, expiration, prompting */

static void test_matching(void)
{
	DasCredMgr* pMgr = new_DasCredMgr();
	const char* sSrv = "https://x.example/das/server";

	int16_t nOne = DasCredMgr_addCred(pMgr, sSrv, "Realm");
	int16_t nTwo = DasCredMgr_addCred(pMgr, sSrv, "Other Realm");
	int16_t nNone = DasCredMgr_addCred(pMgr, "https://y.example/flex", NULL);
	DasCredMgr_setSecret(pMgr, nOne, DASAUTH_BASIC, "d2lkZTp3aWRl", NULL);
	DasCredMgr_setSecret(pMgr, nTwo, DASAUTH_BASIC, "ZHNldDpkc2V0", NULL);
	DasCredMgr_setSecret(pMgr, nNone, DASAUTH_BEARER, "abc.def-ghi_jkl~", NULL);

	/* Any URL on the server finds the realm's login */
	if(findCred(pMgr, "https://x.example/das/server/source/juno/wav/survey/flex",
	            "Realm", true, NULL) != nOne)
		FAIL("A source URL did not find its server's login");
	if(findCred(pMgr, "https://x.example/das/server?dataset=Cassini/RPWS/Survey",
	            "Realm", true, NULL) != nOne)
		FAIL("A das2 URL did not find its server's login");
	if(findCred(pMgr, sSrv, "Other Realm", true, NULL) != nTwo)
		FAIL("The second realm on a server did not find its own login");
	if(findCred(pMgr, sSrv, "Third Realm", true, NULL) != DASCRED_NONE)
		FAIL("A realm with no login matched");
	if(findCred(pMgr, "http://x.example/das/server", "Realm", true, NULL) != DASCRED_NONE)
		FAIL("Plain http found the https login");
	if(findCred(pMgr, "https://x.example.org/das/server", "Realm", true, NULL) != DASCRED_NONE)
		FAIL("Another host found the login");

	/* No realm means a server that names none, not every realm */
	if(findCred(pMgr, "https://y.example/flex", NULL, true, NULL) != nNone)
		FAIL("A record with no realm did not match a request with none");
	if(findCred(pMgr, "https://y.example/flex", "", true, NULL) != nNone)
		FAIL("An empty realm is not the same as none");
	if(findCred(pMgr, "https://y.example/flex", "Whatever", true, NULL) != DASCRED_NONE)
		FAIL("A record with no realm matched a request that names one");
	if(findCred(pMgr, sSrv, NULL, true, NULL) != DASCRED_NONE)
		FAIL("A request with no realm matched a record that has one");

	char sAuth[DASCRED_AUTH_SZ];
	if((_DasCredMngr_getHttpAuth(pMgr, "https://y.example/flex", NULL, sAuth,
	    sizeof(sAuth)) != nNone) || (strcmp(sAuth, "Bearer abc.def-ghi_jkl~") != 0))
		FAIL("Bearer header value is '%s'", sAuth);

	/* Characters that could split a header or the key file are refused */
	if(DasCredMgr_setSecret(pMgr, nNone, DASAUTH_BEARER, "abc\r\nX-Evil: 1", NULL) <= 0)
		FAIL("A secret with a line break was taken");
	if(DasCredMgr_addCred(pMgr, "https://z.example", "a|b") != -1)
		FAIL("A realm with '|' was taken");
	expectSecret(pMgr, nNone, "abc.def-ghi_jkl~", "after a refused secret");

	del_DasCredMgr(pMgr);
}

/* How a URL becomes the server a login is filed under */
static void test_origin(void)
{
	const char* aCase[][2] = {
		{"https://host/das/stream/source/a/b/flex?x=1#frag", "https://host"},
		{"HTTPS://Host.Example.ORG:443/",                    "https://host.example.org"},
		{"https://host:8443/das",                            "https://host:8443"},
		{"http://host:80",                                   "http://host"},
		{"http://host:443/x",                                "http://host:443"},
		{"https://user:pw@host/x",                           "https://host"},
		{"https://[2001:DB8::1]:8443/x",                     "https://[2001:db8::1]:8443"},
	};
	char sBuf[DASCRED_SRV_SZ];
	for(size_t u = 0; u < sizeof(aCase)/sizeof(aCase[0]); ++u){
		if(!dascred_origin(aCase[u][0], sBuf, sizeof(sBuf)) || (strcmp(sBuf, aCase[u][1]) != 0))
			FAIL("Server of '%s' is '%s', expected '%s'", aCase[u][0], sBuf, aCase[u][1]);
	}
	const char* aBad[] = {"host/path", "", "https:///path", "https://ho st/"};
	for(size_t u = 0; u < sizeof(aBad)/sizeof(aBad[0]); ++u){
		if(dascred_origin(aBad[u], sBuf, sizeof(sBuf)) || (sBuf[0] != '\0'))
			FAIL("'%s' was taken as a server, '%s'", aBad[u], sBuf);
	}
	char sSmall[12];
	if(dascred_origin("https://host.example.org/", sSmall, sizeof(sSmall)))
		FAIL("A server that does not fit its buffer was written");
	if(dascred_origin(NULL, sBuf, sizeof(sBuf))) FAIL("A NULL URL was taken as a server");
}

static void test_states(void)
{
	DasCredMgr* pMgr = new_DasCredMgr();
	const char* sUrl = "https://x.example/das/server/source/a/b/flex?read.time.min=2020-01-01";
	const char* sOther = "https://x.example/das/server/source/c/d/flex";
	prompt_ctx ctx = {0};
	char sAuth[DASCRED_AUTH_SZ];

	/* Nothing stored and no prompt: nothing to send */
	if(_DasCredMngr_getHttpAuth(pMgr, sUrl, "R", sAuth, sizeof(sAuth)) != DASCRED_NONE)
		FAIL("getHttpAuth with no credential and no prompt found something");

	DasCredMgr_setPrompt(pMgr, testPrompt, &ctx);
	void* pUser = NULL;
	if((DasCredMgr_prompt(pMgr, &pUser) != testPrompt)||(pUser != &ctx))
		FAIL("getPrompt does not return what was set");

	/* The prompt is told the server the login is for and the request that
	   drew the 401 */
	int16_t nCred = _DasCredMngr_getHttpAuth(pMgr, sUrl, "R", sAuth, sizeof(sAuth));
	if((nCred < 1)||(ctx.nCalls != 1)||(strcmp(sAuth, "Basic c29tZXVzZXI6cGFzc3dvcmQx") != 0))
		FAIL("Prompted login gave '%s' after %d prompts", sAuth, ctx.nCalls);
	if((strcmp(ctx.sServer, "https://x.example") != 0)||(strcmp(ctx.sUrl, sUrl) != 0))
		FAIL("The prompt was told server '%s' and URL '%s'", ctx.sServer, ctx.sUrl);

	/* Another source on that server and realm is not asked about */
	if((_DasCredMngr_getHttpAuth(pMgr, sOther, "R", sAuth, sizeof(sAuth)) != nCred)||
	   (ctx.nCalls != 1))
		FAIL("A second source in the realm prompted again");

	/* A refused secret is not sent again on its own, to any source there */
	_DasCredMngr_authFailed(pMgr, nCred, "Credentials not accepted by remote server");
	DasCred cred;
	init_DasCred(&cred, NULL, 0, NULL, 0);
	if((findCred(pMgr, sUrl, "R", false, &cred) != nCred)||
	   !(cred.flags & DASCRED_REJECTED))
		FAIL("authFailed did not flag the credential");
	if(findCred(pMgr, sOther, "R", true, NULL) != DASCRED_NONE)
		FAIL("A rejected credential still counts as valid");
	_DasCredMngr_getHttpAuth(pMgr, sUrl, "R", sAuth, sizeof(sAuth));
	if(ctx.nCalls != 2) FAIL("A rejected login did not lead to a prompt");
	if(findCred(pMgr, sOther, "R", true, NULL) != nCred)
		FAIL("The new login did not clear the rejection for the whole realm");

	/* An expired one is the same */
	int64_t nPast = (int64_t)time(NULL) - 3600;
	DasDatum expires;
	DasDatum_set(&expires, (const uint8_t*)&nPast, DASVT_LONG, 0, DASUNITS_T1970);
	DasCredMgr_setSecret(pMgr, nCred, DASAUTH_BEARER, "old.token", &expires);
	if((findCred(pMgr, sUrl, "R", false, &cred) != nCred)||
	   !(cred.flags & DASCRED_EXPIRED)||DasDatum_isNull(&cred.expires))
		FAIL("Expired token not flagged");
	DasCredMgr_setPrompt(pMgr, NULL, NULL);
	if(_DasCredMngr_getHttpAuth(pMgr, sUrl, "R", sAuth, sizeof(sAuth)) != DASCRED_NONE)
		FAIL("An expired token was sent");

	/* DASAUTH_NONE clears the secret but keeps the record */
	DasCredMgr_setSecret(pMgr, nCred, DASAUTH_NONE, NULL, NULL);
	if((findCred(pMgr, sUrl, "R", false, &cred) != nCred)||
	   (cred.scheme != DASAUTH_NONE)||(DasCredMgr_secret(pMgr, nCred, NULL, 0) != 0))
		FAIL("Clearing a secret did not leave an empty record");

	if(DasCredMgr_secret(pMgr, 9999, NULL, 0) != DASCRED_NONE)
		FAIL("An unknown ID found a secret");

	del_DasCredMgr(pMgr);
}

/* What a refusal does to the key file.  A password that worked and then
   stopped is saved as rejected, so other programs do not send it.  One
   refused before any server took it is a typing mistake and is not saved,
   and what the store held for that server and realm stays. */
static void test_refusals(const char* sDir)
{
	char sFile[256];
	snprintf(sFile, sizeof(sFile), "%s" DSEP "cred_test4.txt", sDir);
	removeStore(sFile);
	const char* sUrl = "https://x.example/das/server/source/a/b/flex";
	char sAuth[DASCRED_AUTH_SZ];

	/* Mistyped with nothing in the store: nothing is written for it */
	DasCredMgr* pMgr = new_DasCredMgr();
	DasCredMgr_setStore(pMgr, sFile);
	int16_t nBad = DasCredMgr_addCred(pMgr, sUrl, "R");
	DasCredMgr_setUserPass(pMgr, nBad, "someuser", "pasword1");
	_DasCredMngr_authFailed(pMgr, nBad, NULL);
	int16_t nElse = DasCredMgr_addCred(pMgr, "https://else.example", "R");
	DasCredMgr_setUserPass(pMgr, nElse, "someuser", "password1");
	if(DasCredMgr_save(pMgr) != 1) FAIL("A save with one mistyped password did not write 1");
	if(strstr(slurp(sFile), "https://x.example") != NULL)
		FAIL("A mistyped password reached the key file:\n%s", slurp(sFile));
	if(findCred(pMgr, sUrl, "R", false, NULL) != nBad)
		FAIL("The mistyped login left memory on save");

	/* Got right at last and taken by a server: written.  DASCRED_UNTRIED
	   is how a caller sees the difference. */
	DasCred cred;
	init_DasCred(&cred, NULL, 0, NULL, 0);
	DasCredMgr_setUserPass(pMgr, nBad, "someuser", "password1");
	if(_DasCredMngr_getHttpAuth(pMgr, sUrl, "R", sAuth, sizeof(sAuth)) != nBad)
		FAIL("The corrected login was not offered");
	if((findCred(pMgr, sUrl, "R", true, &cred) != nBad) || !(cred.flags & DASCRED_UNTRIED))
		FAIL("A login no server has taken is not flagged untried");
	_DasCredMngr_authAccepted(pMgr, nBad);
	if((findCred(pMgr, sUrl, "R", true, &cred) != nBad) || (cred.flags & DASCRED_UNTRIED))
		FAIL("A login a server took is still flagged untried");
	if((findCred(pMgr, "https://else.example", "R", true, &cred) != nElse) ||
	   (cred.flags & DASCRED_UNTRIED))
		FAIL("A login that was saved is still flagged untried");
	if(DasCredMgr_save(pMgr) != 2) FAIL("The accepted login was not saved");
	if(strstr(slurp(sFile), "https://x.example|R|basic|[000000]c29tZXVzZXI6cGFzc3dvcmQx") == NULL)
		FAIL("Accepted login not in the key file:\n%s", slurp(sFile));

	/* Mistyped over a good one that is in the store: the store's line
	   stays, and a load brings the good one back */
	DasCredMgr_setUserPass(pMgr, nBad, "someuser", "pasword1");
	_DasCredMngr_authFailed(pMgr, nBad, NULL);
	DasCredMgr_save(pMgr);
	if(strstr(slurp(sFile), "https://x.example|R|basic|[000000]c29tZXVzZXI6cGFzc3dvcmQx") == NULL)
		FAIL("A mistyped password replaced the good line:\n%s", slurp(sFile));
	DasCredMgr_load(pMgr);
	if(findCred(pMgr, sUrl, "R", true, NULL) != nBad)
		FAIL("Loading did not bring the stored login back over a mistyped one");
	expectSecret(pMgr, nBad, "c29tZXVzZXI6cGFzc3dvcmQx", "restored login");

	/* The stored one refused, as after a password change: the mark is saved */
	_DasCredMngr_authFailed(pMgr, nBad, NULL);
	DasCredMgr_save(pMgr);
	if(strstr(slurp(sFile), "https://x.example|R|basic|[000001]c29tZXVzZXI6cGFzc3dvcmQx") == NULL)
		FAIL("A stored login that was refused is not marked in the key file:\n%s",
		     slurp(sFile));

	DasCredMgr* pB = new_DasCredMgr();
	DasCredMgr_setStore(pB, sFile);
	DasCredMgr_load(pB);
	if(findCred(pB, sUrl, "R", true, NULL) != DASCRED_NONE)
		FAIL("Another program would send a login marked rejected in the key file");
	if(findCred(pB, "https://else.example/any/source", "R", true, NULL) < 1)
		FAIL("A refusal on one server touched the login for another");

	del_DasCredMgr(pB);
	del_DasCredMgr(pMgr);
	removeStore(sFile);
}

/* What a person types at the prompt is written once a server has taken it,
   not before, and DasCredMgr_termSave() is how a terminal program does it */
static void test_typed(const char* sDir)
{
	char sFile[256];
	snprintf(sFile, sizeof(sFile), "%s" DSEP "cred_sub" DSEP "cred_test5.txt", sDir);
	removeStore(sFile);
	const char* sUrl = "https://x.example/das/server/source/a/b/flex";
	char sAuth[DASCRED_AUTH_SZ];
	prompt_ctx ctx = {0};

	DasCredMgr* pMgr = new_DasCredMgr();
	if(DasCredMgr_termSave(pMgr, "test") != 0) FAIL("termSave with no store is not 0");
	DasCredMgr_setStore(pMgr, sFile);
	DasCredMgr_setPrompt(pMgr, testPrompt, &ctx);
	if(DasCredMgr_termSave(pMgr, "test") != 0) FAIL("termSave with nothing held is not 0");
	if(dasfs_isFile(sFile)) FAIL("termSave with nothing held made a key file");

	/* Typed, sent, not answered yet: the request might still fail */
	int16_t nCred = _DasCredMngr_getHttpAuth(pMgr, sUrl, "R", sAuth, sizeof(sAuth));
	if((nCred < 1)||(ctx.nCalls != 1)) FAIL("The prompt was not asked");
	if(DasCredMgr_termSave(pMgr, "test") != 0) FAIL("A typed login no server took was announced");
	if(dasfs_isFile(sFile)) FAIL("A typed login no server took was written");

	/* One the program sets itself is the program's to save.  It is written,
	   in a directory that was not there, without the typed one and without
	   remark: no server has taken it either */
	int16_t nTok = DasCredMgr_addCred(pMgr, "https://tok.example", NULL);
	DasCredMgr_setSecret(pMgr, nTok, DASAUTH_BEARER, "a.token", NULL);
	if(DasCredMgr_termSave(pMgr, "test") != 0) FAIL("A secret no server took was announced");
	if(strstr(slurp(sFile), "https://tok.example||bearer|[000000]a.token") == NULL)
		FAIL("A program's own secret was not saved:\n%s", slurp(sFile));
	if(strstr(slurp(sFile), "https://x.example") != NULL)
		FAIL("A typed login no server took rode along on a save:\n%s", slurp(sFile));

	/* Taken: written, and said once */
	_DasCredMngr_authAccepted(pMgr, nCred);
	printf("INFO: one 'credentials for \"R\" saved' line is expected on stderr\n");
	fflush(stdout);
	if(DasCredMgr_termSave(pMgr, "test") != 1) FAIL("termSave did not announce the login a server took");
	if(strstr(slurp(sFile), "https://x.example|R|basic|[000000]c29tZXVzZXI6cGFzc3dvcmQx") == NULL)
		FAIL("termSave did not write the login:\n%s", slurp(sFile));
	if(DasCredMgr_termSave(pMgr, "test") != 0) FAIL("termSave announced the same login twice");

	/* Refused later: the mark is written, and nothing is said */
	_DasCredMngr_authFailed(pMgr, nCred, NULL);
	if(DasCredMgr_termSave(pMgr, "test") != 0) FAIL("termSave announced a refusal");
	if(strstr(slurp(sFile), "https://x.example|R|basic|[000001]") == NULL)
		FAIL("termSave did not write the rejected mark:\n%s", slurp(sFile));

	del_DasCredMgr(pMgr);
	removeStore(sFile);
}

/* Replaced secrets are tombstoned and the array rebuilt once dead rows
   outweigh live ones; every record must still find its own secret after */
static void test_compact(void)
{
	DasCredMgr* pMgr = new_DasCredMgr();
	int16_t nKeep = DasCredMgr_addCred(pMgr, "https://keep.example", NULL);
	int16_t nTurn = DasCredMgr_addCred(pMgr, "https://turn.example", NULL);
	DasCredMgr_setSecret(pMgr, nKeep, DASAUTH_BEARER, "keep.me", NULL);

	static char sTok[3001];
	for(int i = 0; i < 6; ++i){
		memset(sTok, 'a' + i, 3000);
		sTok[3000] = '\0';
		DasCredMgr_setSecret(pMgr, nTurn, DASAUTH_BEARER, sTok, NULL);
	}
	expectSecret(pMgr, nKeep, "keep.me", "after compaction");
	expectSecret(pMgr, nTurn, sTok, "turned over secret");
	del_DasCredMgr(pMgr);
}

/* A hash made from a user name and password is a C string.  The encoder's
   output lengths here (24, 8 and 36 bytes) include ones with no slack in a
   typical heap block, so a missing terminator shows under valgrind. */
static void test_base64(void)
{
	const char* aPair[][3] = {
		{"someuser",    "password1",       "c29tZXVzZXI6cGFzc3dvcmQx"},
		{"al",          "pw",              "YWw6cHc="},
		{"a_user_name", "a_long_password", "YV91c2VyX25hbWU6YV9sb25nX3Bhc3N3b3Jk"},
	};
	DasCredMgr* pMgr = new_DasCredMgr();
	int16_t nCred = DasCredMgr_addCred(pMgr, "https://a.new.one/server", "The Realm");

	for(int i = 0; i < 3; ++i){
		char sPair[64];
		snprintf(sPair, sizeof(sPair), "%s:%s", aPair[i][0], aPair[i][1]);
		size_t uLen = 0;
		char* sEnc = dasb64_encode((const unsigned char*)sPair, strlen(sPair), &uLen);
		if((sEnc == NULL) || (uLen != strlen(aPair[i][2])) || (strcmp(sEnc, aPair[i][2]) != 0))
			FAIL("base64 of '%s' is not the string '%s'", sPair, aPair[i][2]);
		free(sEnc);

		if(DasCredMgr_setUserPass(pMgr, nCred, aPair[i][0], aPair[i][1]) != DAS_OKAY)
			FAIL("Could not set user %s", aPair[i][0]);
		expectSecret(pMgr, nCred, aPair[i][2], aPair[i][0]);
	}

	if(DasCredMgr_setUserPass(pMgr, nCred, "bad:name", "pw") <= 0)
		FAIL("A user name with a colon was taken");

	del_DasCredMgr(pMgr);
}

/* The refusals tested here are deliberate, so their daserrf() messages
   are dropped; everything else prints as usual.  The return codes are what
   the checks look at. */
static void _dropErrors(const DasLogMsg* pMsg, void* pUser)
{
	(void)pUser;
	if(pMsg->errCode == DAS_OKAY) daslog_stderr(pMsg, NULL);
}

/* ************************************************************************* */

int main(int argc, char** argv)
{
	/* Errors return, several tests cause them on purpose */
	DasLogHook hook = {_dropErrors, NULL};
	daslib_init(argv[0], DASERRDISP_RET, DASLOG_INFO, &hook);

	if(argc < 2){
		printf("ERROR: Working directory not provided on the command line\n");
		return 64;
	}

	test_roundTrip(argv[1]);
	test_oddLines(argv[1]);
	test_merge(argv[1]);
	test_origin();
	test_matching();
	test_states();
	test_refusals(argv[1]);
	test_typed(argv[1]);
	test_compact();
	test_base64();

	if(g_nFails > 0){
		printf("ERROR: TestCredMngr had %d failure(s)\n", g_nFails);
		return 64;
	}
	daslog_info("All credentials handling tests passed.");
	return 0;
}
