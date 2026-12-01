/* Copyright (C) 2017-2026 Chris Piker <chris-piker@uiowa.edu>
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

/** @file creds.h
 * Logins for das servers, see DasCredMgr
 */

#ifndef _das_creds_h_
#define _das_creds_h_

#include <das3/datum.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @addtogroup network
 * @{
 */

/* ************************************************************************* */
/* Sizes and return values */

/* The largest strings this version holds, terminator included.  Buffers this
 * size never come back short.  Later versions may hold more; a caller that
 * sized to these then gets DASCRED_SHORT, never an overrun. */
#define DASCRED_SRV_SZ     256  /**< Server, as dascred_origin() writes it */
#define DASCRED_REALM_SZ   128  /**< Authentication realm */
#define DASCRED_SECRET_SZ 8192  /**< Secret, about the largest HTTP header */
#define DASCRED_USER_SZ    128  /**< User name from a prompt */
#define DASCRED_PASS_SZ    128  /**< Password from a prompt */
#define DASCRED_STORE_SZ   512  /**< Key file path */

/** A credential was found, but a buffer was too small for one of its strings.
 * What fit is copied and terminated. */
#define DASCRED_SHORT -1

/** No credential matched, or one has no secret.  Not an error, nothing is
 * logged. */
#define DASCRED_NONE  -2

/* ************************************************************************* */
/* Credentials */

/** How a secret is presented to a server */
typedef enum das_auth_e {
	DASAUTH_NONE,    /**< No secret is set */
	DASAUTH_BASIC,   /**< HTTP Basic, the secret is base64 of "user:password" */
	DASAUTH_BEARER   /**< A bearer token, as from an OAuth 2.0 login */
} das_auth;

/** The server refused this secret (HTTP 401).  A rejected secret is never sent
 * again on its own; a new one from DasCredMgr_setSecret() clears this. */
#define DASCRED_REJECTED 0x00000001

/** The secret's expiration time has passed.  Worked out when the record is
 * copied out, never stored. */
#define DASCRED_EXPIRED  0x01000000

/** The secret was set by this manager and has neither been saved nor taken
 * by a server yet.  A program that saves only logins that work watches for
 * this to clear.  Worked out when the record is copied out, never stored. */
#define DASCRED_UNTRIED  0x02000000

/** A copy of one credential record, made for the caller
 *
 * This is how the manager reports a credential.  It never carries the secret
 * itself, see DasCredMgr_secret() for that.  The caller owns the string
 * buffers and says where they are and how big they are, usually with
 * init_DasCred(); the manager only copies into them.  A buffer pointer of
 * NULL with a size of 0 means that string is not wanted.
 *
 * @code
 *   char sServer[DASCRED_SRV_SZ];
 *   char sRealm[DASCRED_REALM_SZ];
 *   DasCred cred;
 *   init_DasCred(&cred, sServer, sizeof(sServer), sRealm, sizeof(sRealm));
 * @endcode
 *
 * The flags are DASCRED_REJECTED, DASCRED_EXPIRED and DASCRED_UNTRIED.  The
 * low 24 bits are kept with the credential, the high 8 are worked out when
 * it is copied.
 */
typedef struct das_cred_t {
	int16_t    id;         /**< The manager's ID for it, > 0 when filled */
	uint32_t   flags;      /**< DASCRED_REJECTED, DASCRED_EXPIRED, DASCRED_UNTRIED */
	das_auth   scheme;     /**< DASAUTH_NONE if it has no secret */
	DasDatum   expires;    /**< DASVT_LONG DASUNITS_T1970, a null datum for never */
	char*  sServer;        /**< Caller's buffer for the server, or NULL */
	size_t uServerSz;      /**< Size of sServer in bytes */
	char*  sRealm;         /**< Caller's buffer for the realm, or NULL */
	size_t uRealmSz;       /**< Size of sRealm in bytes */
} DasCred;

/** Point a credential record at the caller's buffers
 *
 * Everything else in the record is cleared and each buffer given is set to
 * an empty string.
 *
 * @param pCred The record
 * @param sServer A buffer for the server, or NULL
 * @param uServerSz Its size in bytes, DASCRED_SRV_SZ is never short
 * @param sRealm A buffer for the realm, or NULL
 * @param uRealmSz Its size in bytes, DASCRED_REALM_SZ is never short
 * @memberof DasCred
 */
DAS_API void init_DasCred(
	DasCred* pCred, char* sServer, size_t uServerSz, char* sRealm,
	size_t uRealmSz
);

/** The server a URL belongs to, the way logins are filed
 *
 * Writes the scheme, host and port of sUrl as "scheme://host[:port]".  The
 * scheme and host are lower cased, the port is left out when it is the
 * scheme's own (80 for http, 443 for https), and a user name in the URL is
 * dropped.  The path, query and fragment are not part of it: a login
 * belongs to the whole server, see DasCredMgr.
 *
 * @param sUrl Any URL on the server
 * @param sBuf Where to write it
 * @param uLen The size of sBuf, DASCRED_SRV_SZ is enough for any server a
 *        manager will hold
 * @returns true if sUrl is a URL with a host and the result fit, false
 *        otherwise with sBuf set to "".  Nothing is logged.
 */
DAS_API bool dascred_origin(const char* sUrl, char* sBuf, size_t uLen);

/* ************************************************************************* */
/* Prompts */

/** A function that asks a person for a user name and password
 *
 * The manager calls one when a server wants a login it does not have, or
 * refused the one it sent.  The built-in one is DasCredMgr_termPrompt(); a program
 * with a window should supply its own.
 *
 * @param pUser    Whatever was given to DasCredMgr_setPrompt()
 * @param sServer  The server asking, as dascred_origin() writes it.  The
 *                 login given will be sent to any URL there that names
 *                 the same realm.
 * @param sRealm   The realm it named, or NULL
 * @param sUrl     The request that was answered with the 401, so the user
 *                 can be told which data source is asking, or NULL
 * @param sMessage Why the user is being asked again, or NULL; for example
 *                 "Credentials not accepted by remote server"
 * @param sUser    Where to put the user name
 * @param uUserSz  The size of sUser, at least DASCRED_USER_SZ
 * @param sPass    Where to put the password
 * @param uPassSz  The size of sPass, at least DASCRED_PASS_SZ
 * @returns true if the user gave a login, even an empty one, false if they
 *          declined
 */
typedef bool (*dasfn_prompt)(
	void* pUser, const char* sServer, const char* sRealm, const char* sUrl,
	const char* sMessage, char* sUser, size_t uUserSz, char* sPass,
	size_t uPassSz
);

/** The built-in prompt, for programs run from a terminal
 *
 * Asks on the terminal itself, not stdin, which may be carrying a stream.
 * The password is not echoed.  It declines, so no login is sent, when the
 * program has no terminal, is not in the foreground, reaches end of input or
 * is given a blank user name.  pUser is not used.
 *
 * A program started with a hidden console would wait at a prompt no one can
 * see, so programs with windows should supply their own.
 */
DAS_API bool DasCredMgr_termPrompt(
	void* pUser, const char* sServer, const char* sRealm, const char* sUrl,
	const char* sMessage, char* sUser, size_t uUserSz, char* sPass,
	size_t uPassSz
);

/* ************************************************************************* */
/* The manager */

/** @class DasCredMgr creds.h <das3/creds.h>
 *
 * Holds the logins for a session and supplies them as servers ask.
 *
 * @par What das logins are for
 *
 * das servers mostly serve open data.  Their logins are a light gate that
 * keeps the curious from picking up pre-release data before it is
 * published, not protection for anything of value.  Do not use an
 * institutional password here.  Logins that do carry institutional weight
 * will come through OAuth 2.0, so that das2C does not see the password.
 *
 * The HTTP functions hand a login only to a server that asks for one with
 * a 401, and only over https.  A redirect to another scheme, host or port
 * drops it; a server there that wants a login asks for its own.
 *
 * https here means encrypted, not verified: server certificates are not
 * checked, by design, so an expired or self-signed certificate does
 * not stop a data request.  That suits a light gate and nothing heavier.
 *
 * Most programs only need four calls: make a manager, point it at a key
 * file, choose how to ask the user for a login, and hand it to the HTTP
 * functions.  The manager supplies credentials when a server asks for them,
 * prompts when it has none, and remembers what worked.
 *
 * @code
 *   DasCredMgr* pMgr = new_DasCredMgr();
 *   DasCredMgr_setStore(pMgr, sKeyFile);
 *   DasCredMgr_load(pMgr);
 *   DasCredMgr_setPrompt(pMgr, DasCredMgr_termPrompt, NULL);
 *
 *   DasHttpResp* pRes = new_DasHttpResp_get(sUrl, "my_prog", pMgr, 6.0);
 *   if(DasHttpResp_isOk(pRes))
 *       ...
 *   del_DasHttpResp(pRes);
 *
 *   DasCredMgr_save(pMgr);
 *   del_DasCredMgr(pMgr);
 * @endcode
 *
 * Nothing happens unless asked for.  A new manager reads no files and
 * prompts no one; it is an empty list in memory until it is given a store
 * and a prompt.
 *
 * @par Credentials
 *
 * Each credential is a record saying where it applies (a server and a
 * realm) and one secret for it.  Records and secrets are set separately:
 * DasCredMgr_addCred() finds or makes the record, DasCredMgr_setSecret() or
 * DasCredMgr_setUserPass() gives it a secret.
 *
 * @code
 *   int16_t nCred = DasCredMgr_addCred(pMgr, sUrl, "My Realm");
 *   if(nCred > 0)
 *       DasCredMgr_setUserPass(pMgr, nCred, sUser, sPass);
 * @endcode
 *
 * The number that comes back, nCred, is the manager's ID for the record.  It
 * is never 0, never reused by that manager, and means nothing to another
 * manager or another run, so do not save it.  A function given an ID for a
 * record that has been removed finds nothing.
 *
 * @par Matching
 *
 * A login belongs to a server and a realm, the protection space of
 * RFC 7617.  The server is the scheme, host and port of a URL, see
 * dascred_origin(); the realm is the name the server gives in its 401.
 * Every URL on that server that advertises that realm gets the same login,
 * so one login covers all the data sources a server keeps behind one realm,
 * however their URLs are spelled:
 *
 *   | URL                                                 | server       |
 *   |-----------------------------------------------------|--------------|
 *   | https://host/das/stream/source/juno/wav/survey/flex | https://host |
 *   | https://host/das/stream?server=dataset&dataset=A/B  | https://host |
 *   | https://host:8443/das/stream/source/a/b/flex        | https://host:8443 |
 *
 * Both must match exactly.  A record with no realm is for a server that
 * names none in its 401 response, which is common for bearer token servers may, 
 * it is not a login for *every* realm there.  These are the rules of this version.
 * Logins that work across servers, as OAuth 2.0 tokens can, may widen the rules
 * later.
 *
 * @par Refusals
 *
 * A 401 answer to a request that carried credentials means the server does not
 * take that secret.  It is marked DASCRED_REJECTED and not sent again, to
 * any end-point, until it is replaced.  A 403 says the server knows who is asking
 * and will not serve this item to this user. It marks nothing and the login goes on
 * being used elsewhere.  
 * 
 * @warning: A server that answers 401 where it means 403 costs its users the
 * login for the whole realm until they give it again.
 *
 * @par Storage
 *
 * The manager keeps credentials between runs only when given a store.  The
 * one store today is a key file, see DasCredMgr_setStore().  It is plain
 * text, protected the way ~/.netrc and ssh keys are, by being readable only
 * by its owner, not by encryption.  A key file that other users can read or
 * change is refused.  Use these functions to change it rather than editing it
 * by hand.
 *
 * A manager is not safe to use from two threads at once.  Two processes may
 * share one key file.
 */
typedef struct das_credmgr_t DasCredMgr;

/** Make an empty credentials manager
 *
 * It has no credentials, no store and no prompt.
 *
 * @returns A new manager, or NULL if memory ran out
 * @memberof DasCredMgr
 */
DAS_API DasCredMgr* new_DasCredMgr(void);

/** Free a credentials manager
 *
 * Secrets are wiped from memory first.  Nothing is saved; call
 * DasCredMgr_save() before this to keep changes.
 * @memberof DasCredMgr
 */
DAS_API void del_DasCredMgr(DasCredMgr* pThis);

/** Find or make the record for a server and realm
 *
 * @param pThis The manager
 * @param sServer Any URL on the server.  Only its scheme, host and port are
 *        kept, see dascred_origin().
 * @param sRealm The realm, or NULL or "" for a server that names none.
 *        Basic logins always have one; bearer token servers may not.
 * @returns The record's ID, > 0, or -1 if sServer is not a URL, a string is
 *        too long or the manager is full
 * @memberof DasCredMgr
 */
DAS_API int16_t DasCredMgr_addCred(
	DasCredMgr* pThis, const char* sServer, const char* sRealm
);

/** Give a record its secret, replacing any it had
 *
 * The secret is stored as given and is what gets sent: for DASAUTH_BASIC the
 * base64 of "user:password" (DasCredMgr_setUserPass() makes that), for
 * DASAUTH_BEARER the token.  Setting a secret clears DASCRED_REJECTED.
 *
 * @param pThis The manager
 * @param nCred The record's ID
 * @param eScheme How the secret is sent.  DASAUTH_NONE removes the secret
 *        and keeps the record.
 * @param sSecret The secret, copied.  Ignored for DASAUTH_NONE.
 * @param pExpires When it stops working, in any time units, or NULL or a null
 *        datum for never
 * @returns DAS_OKAY, DASCRED_NONE for an unknown ID, or a positive error
 *        code for a secret that is too long or not a time
 * @memberof DasCredMgr
 */
DAS_API int DasCredMgr_setSecret(
	DasCredMgr* pThis, int16_t nCred, das_auth eScheme, const char* sSecret,
	const DasDatum* pExpires
);

/** Give a record an HTTP Basic login from a user name and password
 *
 * Makes the DASAUTH_BASIC secret and calls DasCredMgr_setSecret() with it.
 * It never expires.
 *
 * @param pThis The manager
 * @param nCred The record's ID
 * @param sUser The user name.  It may not contain a colon (RFC 7617).
 * @param sPass The password
 * @returns DAS_OKAY, DASCRED_NONE for an unknown ID, or a positive error
 *        code for a bad user name or a login that is too long
 * @memberof DasCredMgr
 */
DAS_API int DasCredMgr_setUserPass(
	DasCredMgr* pThis, int16_t nCred, const char* sUser, const char* sPass
);

/** Forget a credential
 *
 * The record and its secret go now, and from the store at the next
 * DasCredMgr_save().
 *
 * @returns DAS_OKAY, or DASCRED_NONE for an unknown ID
 * @memberof DasCredMgr
 */
DAS_API int DasCredMgr_rmCred(DasCredMgr* pThis, int16_t nCred);

/** Find the credential for a server and realm
 *
 * @code
 *   DasCred cred;
 *   init_DasCred(&cred, NULL, 0, NULL, 0);
 *
 *   if(DasCredMgr_findCred(pMgr, sUrl, "My Realm", true, &cred) == DAS_OKAY){
 *       char sTok[DASCRED_SECRET_SZ];
 *       DasCredMgr_secret(pMgr, cred.id, sTok, sizeof(sTok));
 *       ...
 *   }
 * @endcode
 *
 * @param pThis The manager
 * @param sServer Any URL on the server, see dascred_origin()
 * @param sRealm The realm, or NULL or "" for a server that names none
 * @param bValidOnly If true, skip credentials with no secret, or one that was
 *        rejected or has expired
 * @param pOut The record to fill in, see init_DasCred()
 * @returns DAS_OKAY, DASCRED_SHORT if a buffer in pOut was too small,
 *        DASCRED_NONE if nothing matched, or a positive error code for bad
 *        arguments
 * @memberof DasCredMgr
 */
DAS_API int DasCredMgr_findCred(
	const DasCredMgr* pThis, const char* sServer, const char* sRealm,
	bool bValidOnly, DasCred* pOut
);

/** Copy out a credential's secret
 *
 * Works like snprintf: at most uLen - 1 bytes and a terminator are written,
 * and the whole length is returned, so a return of uLen or more means the
 * buffer was too small.  sBuf may be NULL when uLen is 0, to ask the length.
 *
 * The copy is the caller's to protect.  Clear it when done, and don't log it.
 *
 * @param pThis The manager
 * @param nCred The record's ID
 * @param sBuf Where to put the secret
 * @param uLen The size of sBuf, DASCRED_SECRET_SZ is never short
 * @returns The secret's length, 0 if the record has none, or DASCRED_NONE
 *        for an unknown ID
 * @memberof DasCredMgr
 */
DAS_API int DasCredMgr_secret(
	const DasCredMgr* pThis, int16_t nCred, char* sBuf, size_t uLen
);

/** The number of credentials held
 * @memberof DasCredMgr
 */
DAS_API int DasCredMgr_numCreds(const DasCredMgr* pThis);

/** Copy out a credential by position, for listing them
 *
 * Positions run from 0 to DasCredMgr_numCreds() - 1.  They are for walking
 * the list once; adding, removing or loading may reorder them.  Keep nCred
 * to refer to a credential later.
 *
 * @param pThis The manager
 * @param i The position
 * @param pOut The record to fill in, see init_DasCred()
 * @returns DAS_OKAY, DASCRED_SHORT if a buffer in pOut was too small, or
 *        DASCRED_NONE if i is out of range
 * @memberof DasCredMgr
 */
DAS_API int DasCredMgr_credAt(
	const DasCredMgr* pThis, int i, DasCred* pOut
);

/** Choose how the manager asks for a login
 *
 * @param pThis The manager
 * @param fPrompt The prompt, DasCredMgr_termPrompt() for a terminal program, or
 *        NULL never to ask
 * @param pUser Handed to every call of fPrompt
 * @returns The prompt it replaces
 * @memberof DasCredMgr
 */
DAS_API dasfn_prompt DasCredMgr_setPrompt(
	DasCredMgr* pThis, dasfn_prompt fPrompt, void* pUser
);

/** The prompt in use, NULL if none
 *
 * @param pThis The manager
 * @param ppUser If not NULL, gets the pUser given with the prompt
 * @memberof DasCredMgr
 */
DAS_API dasfn_prompt DasCredMgr_prompt(
	const DasCredMgr* pThis, void** ppUser
);

/* ************************************************************************* */
/* Stores */

/** Keep credentials in a key file
 *
 * This only says where; nothing is read or written until
 * DasCredMgr_load() or DasCredMgr_save().  Credentials already held stay,
 * so loading from one store, switching, and saving moves them.
 *
 * The file is made readable only by its owner.  It need not exist yet.
 * Programs sharing it take turns through an empty file beside it, sPath with
 * ".sync" added.  That file stays; deleting it never fixes a stuck program.
 *
 * @param pThis The manager
 * @param sPath The file, or NULL to have no store
 * @returns DAS_OKAY, or a positive error code for a path longer than
 *        DASCRED_STORE_SZ - 1
 * @memberof DasCredMgr
 */
DAS_API das_errcode DasCredMgr_setStore(
	DasCredMgr* pThis, const char* sPath
);

/** Where credentials are kept, for messages
 *
 * @returns "file:" and the path for a key file, or "" for no store.  The part
 *        before the colon names the kind of store.
 * @memberof DasCredMgr
 */
DAS_API const char* DasCredMgr_store(const DasCredMgr* pThis);

/** Merge credentials from the store into memory
 *
 * Where a record is in both, the store's secret wins.  A credential this
 * manager got from the store and has not changed since, which the store no
 * longer has, was removed by another process and is removed here too.
 *
 * A key file that does not exist yet holds nothing, which is not an error.
 * One that other users can read or change, or that belongs to someone else,
 * is refused, as ssh refuses such keys; the error says how to fix it.
 *
 * @returns The number of credentials added or changed, or -1 if there is no
 *        store or it could not be read
 * @memberof DasCredMgr
 */
DAS_API int DasCredMgr_load(DasCredMgr* pThis);

/** Write the credentials to the store
 *
 * The store is read again first and merged, so processes sharing a key file
 * keep each other's changes.  This manager's changes since it last loaded or
 * saved win, including removals; for everything else the store's version is
 * kept, and taken into memory as DasCredMgr_load() would.  Rejected and
 * expired credentials are saved too, with their flags, so that other
 * programs do not send them either.  Two kinds of DASCRED_UNTRIED secret
 * are not written, and the store keeps what it had for that server and
 * realm: one a server has refused, a mistyped password, and one that came
 * from the prompt, until a server takes it.  A secret the program set
 * itself with DasCredMgr_setSecret() is written when it asks.  A key file is replaced whole, so a crash
 * part way through leaves the old one, and is refused for the same reasons
 * as in DasCredMgr_load().
 *
 * @returns The number of credentials in the store afterward, or -1 if there
 *        is no store or it could not be written
 * @memberof DasCredMgr
 */
DAS_API int DasCredMgr_save(DasCredMgr* pThis);

/** Save what servers have taken, and say so, for programs run from a terminal
 *
 * The companion of DasCredMgr_termPrompt().  Writes the store if this
 * manager holds anything the store does not, and prints one line on
 * standard error for each credential a server has newly taken:
 *
 * @code
 *   das_fetch: credentials for "Juno Team" saved in /home/me/.das/servers
 * @endcode
 *
 * The directory for the key file is made if need be.  With nothing new
 * this does nothing and costs nothing, so call it after each request as
 * well as on the way out: a program reading a long body may be stopped
 * before it gets to its exit, by Ctrl-C or a closed pipe, long after the
 * server took the login.
 *
 * What a person typed at the prompt and no server has taken yet is not
 * written, see DasCredMgr_save().
 *
 * @param pThis The manager, with a store set
 * @param sProg The program's name, to start the message with
 * @returns The number of credentials announced, 0 if nothing was new or
 *        there is no store, or -1 if the store could not be written, after
 *        saying so on standard error
 * @memberof DasCredMgr
 */
DAS_API int DasCredMgr_termSave(DasCredMgr* pThis, const char* sProg);

/** @} */

#ifdef __cplusplus
}
#endif

#endif /* _das_creds_h_ */
