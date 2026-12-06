/* Copyright (C) 2024-2026   Chris Piker <chris-piker@uiowa.edu>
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

/* ****************************************************************************
 das3_cdf: Convert incoming das2 or das3 stream to a CDF file

   Can also issue a query to download data from a server

**************************************************************************** */

#define _POSIX_C_SOURCE 200809L   /* mkdtemp() */

/* With a POSIX level set, macOS hides mkdtemp() unless asked */
#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#endif

#include <stdio.h>
#include <inttypes.h>
#include <string.h>
#include <stdbool.h>
#include <assert.h>
#include <stdlib.h>
#include <ctype.h>
#ifdef _WIN32
#define strcasecmp _stricmp
#define strncasecmp _strnicmp
#else
#include <strings.h>
#include <unistd.h> 
#include <signal.h>
#include <errno.h>
#define NEW_FILE_MODE S_IRUSR|S_IWUSR|S_IRGRP|S_IWGRP|S_IROTH
#endif

#include <cdf.h>

#include <das3/core.h>
#include <das3/creds.h>
#include <das3/http.h>

/* core.h stops at the generic layer on purpose; the formalisms are opt-in */
#include <das3/form_vec.h>
#include <das3/form_pos.h>
#include <das3/form_cplx.h>
#include <das3/form_rot.h>

#define PROG "das3_cdf"
#define PERR 63

/* Components in the widest composite das2C defines, a 3;3 rotation matrix.
   Used to size the per-component label buffers. */
#define DASCDF_COMP_STR_SZ 32  /* room for one component label or units string */
#define DASCDF_MAX_ATTR_MAP 16 /* --prop-map entries */

#define CRED_FILE     "creds"      /* under dasfs_userDir() */

#define LOC_PATH_LEN 256

#define MAX_VAR_NAME_LEN 64

#define VAR_MAP_MAX_LINE 256

/* For help text only, dasfs_userDir() and _sysTmpDir() do the lookups.
   HELP_TEMP_DIR is printed through a %s, HELP_TEMP_HOW is part of the format
   so it must not contain a percent sign. */
#ifdef _WIN32
#define HELP_USERDIR  "%USERPROFILE%\\.das"
#define HELP_TEMP_DIR "%TEMP%, then %TMP%, then the current directory"
#define HELP_TEMP_HOW \
"                 The file is named d3cdf-tmp-PID.cdf and is removed when the\n" \
"                 program ends.\n"
#else
#define HELP_USERDIR  "$HOME/.das"
#define HELP_TEMP_DIR "$TMPDIR, or /tmp if TMPDIR is not set"
#define HELP_TEMP_HOW \
"                 Each run works in a subdirectory of its own there, named\n" \
"                 d3cdf-XXXXXX, and removes it when it ends or is stopped by\n" \
"                 a signal.  The home directory is not used, the accounts web\n" \
"                 servers run under often can not write to theirs.\n"
#endif

/* Add a little user-flag for arrays so we know which ones to clear after 
   a batch write */

/* TT2000 fill is more negative then LLONG_MIN, so it can't be written in C
   code directly (won't compile) so write it as raw bytes. 

   LLONG_MIN is -9223372036854775807, but we need -9223372036854775808
*/
#ifdef DASHOST_LSB_FIRST
const uint8_t g_tt2kfill[8] = {0,   0,0,0, 0,0,0,0x80};
#else
const uint8_t g_tt2kfill[8] = {0x80,0,0,0, 0,0,0,   0};
#endif

/* Handle lack of const qualifier in cdf lib that should really be there */
#define CDFvarId(id, str) CDFgetVarNum((id), (char*) (str))
#define CDFattrId(id, str) CDFgetAttrNum((id), (char*) (str))

/* ************************************************************************* */
/* Globals */

/* The default memory threshold, don't write data to disk until a dateset is
   bigger then this (except onClose) */
#define DEF_FLUSH_BYTES 16777216;   /* 16 MBytes */

#define THRESH "16 MB"

typedef struct var_cdf_info{
	long iCdfId;
	long nRecsWritten;
	long nPadLen;   /* CDF string width for variable length text, else 0 */
} var_cdf_info_t;

var_cdf_info_t* g_pVarCdfInfo;
size_t g_uMaxVars = 0;
size_t g_uNextVar = 0;

var_cdf_info_t* nextVarInfo(){
	if(g_uNextVar >= g_uMaxVars){
		daserrf(PERR, "At present only %zu variables are supported in a CDF"
			" but that's easy to change.", g_uMaxVars
		);
		return NULL;
	}
	var_cdf_info_t* pRet = g_pVarCdfInfo + g_uNextVar;
	++g_uNextVar;
	return pRet;
}

#define DasVar_addCdfInfo(P)  DasDesc_setUser((DasDesc*)(P), nextVarInfo())
#define DasVar_cdfId(P)       ( ( (var_cdf_info_t*)DasDesc_user((DasDesc*)(P)) )->iCdfId)
#define DasVar_cdfIdPtr(P)   &( ( (var_cdf_info_t*)DasDesc_user((DasDesc*)(P)) )->iCdfId)
#define DasVar_cdfStart(P)    ( ( (var_cdf_info_t*)DasDesc_user((DasDesc*)(P)) )->nRecsWritten)
#define DasVar_cdfIncStart(P, S)  ( ( (var_cdf_info_t*)DasDesc_user((DasDesc*)(P)) )->nRecsWritten += S)
#define DasVar_cdfPadLen(P)   ( ( (var_cdf_info_t*)DasDesc_user((DasDesc*)(P)) )->nPadLen)

#define DROP_VAR_ID -1
#define DasVar_cdfDrop(P)     (DasVar_cdfId(P) == DROP_VAR_ID)

/* ************************************************************************* */
void prnHelp()
{
	printf(
"SYNOPSIS\n"
"   " PROG " - Output das v2 and v3 streams as a CDF (Common Data Format) file\n"
"\n");

	printf(
"USAGE\n"
"   " PROG " [options] [< DAS_STREAM]\n"
"\n");

	printf(
"DESCRIPTION\n"
"   By default " PROG " reads a das2 or das3 stream from standard input and\n"
"   writes a CDF file to standard output.  Unlike most das stream processors\n"
"   " PROG " is *not* a good filter.  It does not start writing ANY output\n"
"   until ALL input is consumed.  This is unavoidable as the CDF format is\n"
"   not a streaming format.  Thus " PROG " generates a temporary file and then\n"
"   feeds that to standard output. If your purpose is to generate a local file\n"
"   anyway, use the '--output' option below to avoid creating a temporary file.\n"
"\n"
"   Data values are written to CDF variables and metadata are written to CDF\n"
"   attributes.  The mapping of stream properties to CDF attributes follows.\n"
"\n"
"      <stream> Properties       -> CDF Global Attributes\n"
"      <dataset> Properties      -> CDF Global Attributes (prefix as needed)\n"
"      <coord>,<data> Properties -> CDF Variable Attributes\n"
"\n"
"   During the metadata mapping, common das3 property names are converted\n"
"   to equivalent ISTP metadata names.  The property conversions are:\n"
"\n"
"      label                 -> LABLAXIS (with units stripped)\n"
"      title,description     -> FIELDNAM\n"
"      summary               -> CATDESC\n"
"      notes                 -> VAR_NOTES\n"
"      format                -> FORMAT\n"
"      frame                 -> FRAME_NAME\n"
"      nominalMin,nominalMax -> LIMITS_NOMINAL_MIN,LIMITS_NOMINAL_MAX\n"
"      scaleMin,scaleMax     -> SCALEMIN,SCALEMAX\n"
"      scaleType             -> SCALETYP\n"
"      avgType               -> AVG_TYPE\n"
"      validMin,validMax     -> VALIDMIN,VALIDMAX\n"
"      warnMin,warnMax       -> LIMITS_WARN_MIN,LIMITS_WARN_MAX\n"
"      varType               -> VAR_TYPE ('support' -> support_data, <data>\n"
"                               elements only; coordinates are always\n"
"                               support_data)\n"
"\n"
"   Note that if a property is named 'cdfName' it is not written to the CDF\n"
"   but instead changes the name of a CDF variable.\n"
"\n"
"   Other CDF attributes are also set based on the data structure type. Some\n"
"   examples are:\n"
"\n"
"      DasVar.units -> UNITS, or UNIT_PTR_N when a composite's components\n"
"                      differ (angles are degrees on a polar pair or in a\n"
"                      curvilinear system)\n"
"      DasAry.fill  -> FILLVAL\n"
"      (algorithm)  -> DEPEND_N\n"
"      label        -> LABL_PTR_N on every composite, one entry per\n"
"                      component; a multi-level internal shape is written\n"
"                      as one CDF dimension in C order\n"
"\n"
"   A composite variable's operation properties are written as attributes.\n"
"   Where ISTP, or the das extensions to it, name the concept, that name is\n"
"   used:\n"
"\n"
"      frame     -> FRAME_NAME\n"
"      body      -> FRAME_ORIGIN (positions only)\n"
"      fixed     -> FRAME_FIXED (positions only, written when true: the\n"
"                   frame rotates with the origin body)\n"
"      system    -> COMPONENT_SYSTEM\n"
"      sysorder  -> COMPONENT_ORDER (vectors and positions, as names in\n"
"                   storage order, ex: r;theta;phi)\n"
"\n"
"   The rest are written in camel case after an 'ops' prefix, ex: opsKind,\n"
"   opsSurface.\n"
"   TENSOR_ORDER and REPRESENTATION_N are set if applicable.  A vector or\n"
"   position with only one component, such as a table of anode polar angles,\n"
"   is written as a plain CDF variable but still gets these attributes.\n"
"\n"
"   ISTP allows one DEPEND_N per dimension.  When a second coordinate runs\n"
"   along the same index, such as per-step time offsets beside an energy\n"
"   table, it is named in AUX_DEPEND_N, and a time offset table also gets\n"
"   OFFSET_OF naming its reference time variable.\n"
"\n"
"   Das3 Composite Values (vectors, rotations etc.) can have multiple internal\n"
"   indices.  In a das3 stream, it is perfectly legal to represent a rotation\n"
"   matrix as rank 2, 3x3 element block.  Following ISTP LABL_PTR_N conventions,\n"
"   composite values such as these are flattened!  A 3x3 rotation matrix would\n"
"   be emitted with a single trailing dimension of length 9.  Thus a rank 2 or\n"
"   higher value does *not* round-trip through a CDF file and back with its\n"
"   structure intact, though its component count is preserved.\n"
"\n"
"   Note that if the input is a legacy das2 stream, it is upgraded internally\n"
"   to the das3 data model prior to writing the CDF file.\n"
"\n");

 
	printf(
"OPTIONS\n"
"   -h,--help     Write this text to standard output and exit.\n"
"\n"
"   -l LEVEL,--log=LEVEL\n"
"                 Set the logging level, where LEVEL is one of 'debug', 'info',\n"
"                 'warning', 'error' in order of decreasing verbosity.  All log\n"
"                 messages go to the standard error channel, the default is 'info'.\n"
"\n"
"   -b MB,--buffer=MB\n"
"                 To avoid constant writes, " PROG " buffers datasets in memory\n"
"                 until they are " THRESH " or larger and then they are written\n"
"                 to disk.  Use this parameter to change the buffer size.  Using\n"
"                 a large value can increase performance for large datasets.  The\n"
"                 special values 'inf', 'infinite' or '∞' can be used to only\n"
"                 write record data after the stream completes.\n"
"\n"
"   -t DIR,--temp-dir=DIR\n"
"                 Directory for the temporary file that is written when run as\n"
"                 a command pipeline filter.  Ignored if -o is given.  The\n"
"                 default is:\n"
"\n"
"                    %s\n"
"\n"
HELP_TEMP_HOW
"\n"
"   -a FILE,--auth-toks=FILE\n"
"                 Read saved server credentials from FILE.  Defaults to\n"
"                 " HELP_USERDIR DASFS_SEPS CRED_FILE ", or the same file under DAS_USERDIR if that\n"
"                 environment variable is set.  A username and password typed\n"
"                 at the prompt are added to it once the server has taken\n"
"                 them, with a line on standard error to say so.\n"
"\n"
"   --no-cred-save\n"
"                 Do not write to the saved server credentials.\n"
"\n"
"   -i URL,--input=URL\n"
"                 Instead of reading from standard input, read from a given URL.\n"
"                 To read from a local file prefix it with 'file://'.  Only\n"
"                 file://, http:// and https:// are supported in this version.\n"
"\n"
"   -m FILE,--map-vars=FILE\n"
"                 Provide a mapping from automatic variable names to CDF variables\n"
"                 The map file has one name pair per line and has pattern:\n"
"\n"
"                    CDF_VAR_NAME = INPUT_PKT_ID INPUT_DIM_NAME [INPUT_ROLE_NAME]\n"
"\n"
"                 The value \"*\" can be used to match any input packet ID. In\n"
"                 general using \"*\" is discouraged, but sometimes handy. The \n"
"                 input variable role can be omitted, if so, it's assumed to be\n"
"                 'center'. The output CDF variable name is on the left hand side.\n"
"                 If the output CDF variable name is - then the corresponding input\n" 
"                 data are dropped.  A pound symbol, \"#\", denotes a comment that\n"
"                 runs to the end of the line.\n"
"\n"
"   -f,--filter-vars\n"
"                 Only output \"data\" variables mentioned in the variable map file.\n"
"                 Thus a map file with identical input and output names can be used\n"
"                 to sub-select das stream inputs.  Support variables needed by the\n"
"                 \"data\" variable are always emitted.\n"
"\n"
"   -o DEST,--output=DEST\n"
"                 Instead of acting as a poorly performing filter, write data\n"
"                 to this location.  If DEST is a file then data will be written\n"
"                 directly to that file. If DEST is a directory then an auto-\n"
"                 generated file name will be used. This is useful when reading\n"
"                 das servers since they provide default filenames.\n"
"\n"
"   -n,--no-istp\n"
"                 Don't automatically add certain ISTP meta-data attributes such as\n"
"                 'Data_version' if they are missing, and keep the CDF types of\n"
"                 global attributes instead of writing them all as text.\n"
"\n"
"   -k,--keep-lower\n"
"                 Keep lower-case properties in the global area.  By default a\n"
"                 stream or dataset property whose name starts with a lower case\n"
"                 letter is dropped there, since ISTP global names are capitalized\n"
"                 and lower-case ones are usually das server plumbing.  Variable\n"
"                 attributes are never dropped.  Renaming (-p) happens first, so\n"
"                 -p promotes one property and -k keeps them all.\n"
"\n"
"   -g KEY1=VAL1,KEY2=VAL2 --global KEY1=VAL1,KEY2=VAL2\n"
"                 A comma separated list of global attributes to add to the output\n"
"                 file. These attributes are applied after any automatic global\n"
"                 attributes and thus override them if present. Use double commas\n"
"                 (,,) or double equals (==) to escape commas or equals characters\n"
"                 in values. Careful! Spaces around equal signs are treated as\n"
"                 spaces in attribute names and values.\n"
"\n"
"   -p FROM:TO[,FROM:TO...],--prop-map=FROM:TO[,FROM:TO...]\n"
"                 Rename output attributes.  Every attribute " PROG " would write\n"
"                 as FROM is written as TO instead, global and variable scope\n"
"                 alike.  This is how a mission's own vocabulary is applied\n"
"                 without teaching " PROG " about the mission; TRACERS files, for\n"
"                 example, use -p FRAME_NAME:COORD_FRAME.\n"
"\n"
"   -s FILE,--skeleton=CDF_FILE\n"
"                 Initialize the output CDF with an empty skeleton CDF file first.\n"
"                 The program \"skeletoncdf\" provided by the NASA-Goddard can be\n"
"                 used to generate a binary CDF skeleton from a text file.  Note:\n"
"                 skeleton files must define *all* the variables needed to capture\n"
"                 the stream. It is common to use `-m` with `-s` so than stream\n"
"                 variables are renamed first before skeleton name matching occurs.\n"
"\n"
"   -r,--remove   Remove the destination file before writing. By default " PROG "\n"
"                 refuses to overwrite an existing output file.  Use with '-o'.\n"
"\n"
"   -c,--clean    Automatically delete any CDFs output files that contain no\n"
"                 record varying data. Use with '-o'.\n"
"\n"
"   -u,-uncompressed\n"
"                 Disable zlib compression.  All variables are written uncompressed.\n"
"                 This is needed for any CDF files submitted to the Planetary Data\n"
"                 system. Per ISTP rules, Epoch variables are not compressed.\n"
"\n", 
HELP_TEMP_DIR);


	printf(
"EXAMPLES\n"
"   1. Convert a local das stream file to a CDF file.\n"
"\n"
"      cat my_data.d3b | " PROG " -o my_data.cdf\n"
"\n"
"   2. Read from a remote das server and write data to the current directory,\n"
"      using the server provided automatic file name in the HTTP headers.\n"
"\n"
"      " PROG " -i \"https://college.edu/mission/inst?beg=2014&end=2015\" -o ./\n"
"\n"
"   3. Create a PDS archive file. Compression is disabled and records are\n"
"      buffered in RAM before writing a single continuous block per variable.\n"
"\n"
"      cat my_pds_data.d3b | " PROG " -o my_pds_data.cdf -u -m infinite\n"
"\n"
"   4. Add a Logical_file_id global attribute to the output file.\n"
"\n"
"      " PROG " -o data.cdf -g Logical_file_id=TS_H0_MSC_20250722_V01 < data.d3b\n"
"\n"
"   5. Create and use a template CDF to add meta-data to the output while\n"
"      renaming output variables.\n"
"\n"
"      Run once to produce metadata and variable mappings:"
"\n"
"      vim my_metadata.skt\n"
"      skeletoncdf my_metadata.skt   # produces an empty CDF for use below\n"
"      vim my_varnames.conf\n"
"\n"
"      Run as needed to produce output files:\n"
"\n"
"      cat my_data.d2s | " PROG " -m my_varnames.conf -s my_metadata.cdf -o ./\n"
"\n"
);

	printf(
"AUTHOR\n"
"   chris-piker@uiowa.edu\n"
"\n");

	printf(
"SEE ALSO\n"
"   * das3_spice, das3_csv\n"
"   * Wiki page https://github.com/das-developers/das2C/wiki/das3_cdf\n"
"   * ISTP CDF guidelines: https://spdf.gsfc.nasa.gov/istp_guide/istp_guide.html\n"
"\n");
}

/* ************************************************************************* */

#define GATTR_BUF_SZ 1024

typedef struct program_options{
	bool bRmFirst;       /* remove output before writing */
	bool bCleanUp;       /* remove output (if not stdout) if records were written */
	bool bUncompressed;  /* don't compress data */
	bool bNoIstp;        /* Don't automatical add some ISTP metadata */
	bool bKeepLower;     /* Keep lower-case properties in the global area */
	bool bFilterVars;    /* Only works if a var-map file is present */
	bool bNoSaveCreds;   /* Leave the saved server credentials as they are */
	size_t uMemThreshold; 
	char aTpltFile[256]; /* Template CDF */
	char aMapFile[256];  /* Variable name mappings */
	char aSource[1024];  /* Input source, http://, file:// etc. */
	char aOutFile[256];  /* Non-filter: output */
	char aTmpDir[256];   /* Filter mode: temp dir */
	char aLevel[32];    
	char aCredFile[256];
	char aGlobAttr[GATTR_BUF_SZ]; 
	char aPropMap[512];  /* Output attribute renames, "FROM:TO,FROM:TO" */
} popts_t;

int parseArgs(int argc, char** argv, popts_t* pOpts)
{
	memset(pOpts, 0, sizeof(popts_t));  /* <- Defaults struct values to 0 */
	pOpts->bRmFirst = false;
	pOpts->bCleanUp = false;
	pOpts->bUncompressed = false;
	pOpts->uMemThreshold = DEF_FLUSH_BYTES;

	char sMemThresh[32] = {'\0'};

	/* Set a few defaults */
	snprintf(
		pOpts->aCredFile, DAS_FIELD_SZ(popts_t, aCredFile) - 1, "%s" DASFS_SEPS CRED_FILE,
		dasfs_userDir()
	);

	strcpy(pOpts->aLevel, "info");

	/* aTmpDir stays empty unless -t is given, see _mkScratch() */

	int i = 0;
	while(i < (argc-1)){
		++i;  /* 1st time, skip past the program name */

		if(argv[i][0] == '-'){
			if(dasarg_isOpt(argv[i], "-h", "--help", NULL)){
				prnHelp();
				exit(0);
			}
			if(dasarg_isOpt(argv[i], "-r", "--remove", NULL)){
				pOpts->bRmFirst = true;
				continue;
			}
			if(dasarg_isOpt(argv[i], "-c", "--clean", NULL)){
				pOpts->bCleanUp = true;
				continue;
			}
			if(dasarg_isOpt(argv[i], NULL, "--no-cred-save", NULL)){
				pOpts->bNoSaveCreds = true;
				continue;
			}
			if(dasarg_isOpt(argv[i], "-n", "--no-istp", NULL)){
				pOpts->bNoIstp = true;
				continue;
			}
			if(dasarg_isOpt(argv[i], "-k", "--keep-lower", NULL)){
				pOpts->bKeepLower = true;
				continue;
			}
			if(dasarg_isOpt(argv[i], "-u", "--uncompressed", NULL)){
				pOpts->bUncompressed = true;
				continue;
			}
			if(dasarg_isOpt(argv[i], "-f", "--filter-vars", NULL)){
				pOpts->bFilterVars = true;
				continue;
			}
			if(dasarg_getOptVal(
				argv, argc, "-b", "--buffer=", &i, sMemThresh, 32
			))
				continue;
			if(dasarg_getOptVal(
				argv, argc, "-s", "--skeleton=", &i, pOpts->aTpltFile, DAS_FIELD_SZ(popts_t,aTpltFile)
			))
				continue;
			if(dasarg_getOptVal(
				argv, argc, "-i", "--input=", &i, pOpts->aSource, DAS_FIELD_SZ(popts_t,aSource)
			))
				continue;
			if(dasarg_getOptVal(
				argv, argc, "-o", "--output=", &i, pOpts->aOutFile, DAS_FIELD_SZ(popts_t,aOutFile)
			))
				continue;
			if(dasarg_getOptVal(
				argv, argc, "-t", "--temp-dir=", &i, pOpts->aTmpDir, DAS_FIELD_SZ(popts_t,aTmpDir)
			))
				continue;
			if(dasarg_getOptVal(
				argv, argc, "-m", "--map-vars=", &i, pOpts->aMapFile, DAS_FIELD_SZ(popts_t,aMapFile)
			))
				continue;
			if(dasarg_getOptVal(
				argv, argc, "-l", "--log=", &i, pOpts->aLevel, DAS_FIELD_SZ(popts_t,aLevel)
			))
				continue;
			if(dasarg_getOptVal(
				argv, argc, "-a", "--auth-toks=", &i, pOpts->aCredFile, DAS_FIELD_SZ(popts_t,aCredFile)
			))
				continue;
			if(dasarg_getOptVal(
				argv, argc, "-g", "--global=", &i, pOpts->aGlobAttr, DAS_FIELD_SZ(popts_t,aGlobAttr)
			))
				continue;
			if(dasarg_getOptVal(
				argv, argc, "-p", "--prop-map=", &i, pOpts->aPropMap, DAS_FIELD_SZ(popts_t,aPropMap)
			))
				continue;
			return daserrf(PERR, "Unknown command line argument %s", argv[i]);
		}
		return daserrf(PERR, "Malformed command line argument %s", argv[i]);
	}

	float fMemUse;
	if(sMemThresh[0] != '\0'){
		if((strncmp(sMemThresh, "inf", 3)==0)||(strcmp(sMemThresh, "∞") == 0)){
			pOpts->uMemThreshold = (sizeof(size_t) == 4 ? 0xFFFFFFFF : 0xFFFFFFFFFFFFFFuLL);
		}
		else{
			if((sscanf(sMemThresh, "%f", &fMemUse) != 1)||(fMemUse < 1))
				return daserrf(PERR, "Invalid memory usage argument, '%s' MB", sMemThresh);
			else
				pOpts->uMemThreshold = ((size_t)fMemUse) * 1048576ull ;
		}
	}

	if(pOpts->bFilterVars && (pOpts->aMapFile[0] = '\0')){
		return daserrf(PERR, "Filtering out \"data\" varibles via '-f', requires a map file, '-m'.");
	}

	return DAS_OKAY;
}

/* ************************************************************************* */
/* Variable Name Maps */

typedef struct var_name_map {
	int  nPktId;
	char sDimName[DASID_SZ];  /* or cdfName can be used for user overrides */
	char sVarRole[DASDIM_ROLE_SZ];
	/* char sOldCdfName[MAX_VAR_NAME_LEN]; */
	char sOutName[MAX_VAR_NAME_LEN];
} var_name_map_t;

/* Load a variable name mapping, last entry is null for sentinel 
 *
 * The expected line name pattern is:
 *
 *     cdf_name = *|pkt_id dimension [role]
 *
 * Only the dimension name is required.
 */
var_name_map_t* loadVarMap(const char* sFile)
{
	daslog_infof("Reading variable name map from %s", sFile);

	FILE* pIn = fopen(sFile, "r");
	if(pIn == NULL){
		daserrf(PERR, "Couldn't open variable name map file '%s'.", sFile);
		return NULL;
	}
	daslog_debugf("Reading variable map from '%s'", sFile);

	var_name_map_t* pMap = NULL; /* Can now use the error goto */

	/* Read once for number of name mappings */
	char* pSep = NULL;
	int iLine = 0;
	int nMaps = 0;
	char aBuf[VAR_MAP_MAX_LINE] = {'\0'};
	char* pStrip = NULL;
	size_t uLen = 0;
	while(fgets(aBuf, VAR_MAP_MAX_LINE - 1, pIn) != NULL){
		++iLine;

		if(aBuf[VAR_MAP_MAX_LINE - 3] != '\0'){
			daserrf(PERR, 
				"%s,line %d: Line greater then %d octets.",sFile, iLine, VAR_MAP_MAX_LINE-3
			);
			goto VAR_MAP_ERROR;
		}

		if((pStrip = dasstr_strip(aBuf, '#')) == NULL) 
			continue;

		uLen = strlen(pStrip);
		if((uLen < 3) || ((pSep = strchr(pStrip+1, '=')) == NULL) || (pStrip[uLen - 1] == '=')){
			daserrf(PERR, "%s, line %d: Syntax error, missing `=` as separator",sFile,iLine);
			goto VAR_MAP_ERROR;
		}

		++nMaps;
	}

	if(nMaps == 0){
		daserrf(PERR, 
			"Variable map file '%s' doesn't have any 'CDF_NAME = DAS_NAME pairs", sFile
		);
		goto VAR_MAP_ERROR;
	}

	/* Read again to make the mapping buffer, over-allocate to get NULL map at end */
	rewind(pIn);
	pMap = (var_name_map_t*) calloc(nMaps+1, sizeof(var_name_map_t));

	int iMap = 0;
	char* pCdfName = NULL;
	char* pDasPath = NULL;
	unsigned short uDasId = 0;
	iLine = 0;
	while(fgets(aBuf, VAR_MAP_MAX_LINE - 1, pIn) != NULL){
		++iLine;

		if((pCdfName = dasstr_strip(aBuf, '#')) == NULL)
			continue;

		pSep = strchr(pCdfName, '=');
		*pSep = '\0';
		pCdfName = dasstr_strip(pCdfName, '\0');
		strncpy(pMap[iMap].sOutName, pCdfName, MAX_VAR_NAME_LEN-1);

		/* This can have up to four sub fields */
		pDasPath = dasstr_strip(pSep + 1, '\0'); 

		/* See if the value starts with a digit.  If so assume it's a packet ID */
		if(pDasPath[0] == '*'){
			pMap[iMap].nPktId = 0; /* Match any packet ID */
			pSep = strchr(pDasPath + 1, ' ');
		}
		else{
			if(!isdigit(pDasPath[0]) ){
				daserrf(PERR, 
					"%s, line %d: Packet ID is not `*` or an integer", sFile, iLine
				);
				goto VAR_MAP_ERROR;
			}

			if((pSep = strchr(pDasPath, ' ')) == NULL){
				daserrf(PERR, 
					"%s, line %d: Packet ID not followed by a dimension name", sFile, iLine
				);
				goto VAR_MAP_ERROR;
			}
			*pSep = '\0';
			
			if( (sscanf(pDasPath, "%hu", &uDasId) != 1) ||(uDasId == 0)){
				daserrf(PERR, 
					"%s, line %d: Could not convert '%s' to a packet ID (aka 16-bit integer > 0).",
					sFile, iLine, pDasPath
				);
				goto VAR_MAP_ERROR;
			}
			pMap[iMap].nPktId = uDasId;
		}

		pDasPath = dasstr_strip(pSep + 1, '\0');

		/* Split off role if appended at the end, or just use 'center' */
		if((pSep = strchr(pDasPath, ' ')) != NULL){
			*pSep = '\0';
			pDasPath = dasstr_strip(pDasPath, '\0');
			strncpy(pMap[iMap].sDimName, pDasPath, DASID_SZ-1);

			pDasPath = dasstr_strip(pSep + 1, '\0'); // Advance to role
		}
		else{
			strncpy(pMap[iMap].sDimName, pDasPath, DASID_SZ-1);
			pDasPath = NULL;			
		}

		/* Set role or default to center */
		if(pDasPath){
			pDasPath = dasstr_strip(pDasPath, '\0');
			if(pDasPath)
				strncpy(pMap[iMap].sVarRole, pDasPath, DASDIM_ROLE_SZ-1);
		}
		
		if(pDasPath == NULL)
			strncpy(pMap[iMap].sVarRole, "center", DASDIM_ROLE_SZ-1);
		
		daslog_debugf("Var Name Map: (%d %s %s) => %s",
			pMap[iMap].nPktId,
			pMap[iMap].sDimName,
			pMap[iMap].sVarRole,
			pMap[iMap].sOutName
		);
		++iMap;
	}

	fclose(pIn);
	return pMap;

VAR_MAP_ERROR:
	fclose(pIn);
	if(pMap != NULL)
		free(pMap);
	return NULL;
}

const char* _VarNameMap_getName(
	const var_name_map_t* pMap, int nPktId, const DasVar* pVar
){
	if(pMap == NULL) return NULL;

	const DasDim* pDim = (const DasDim*) DasDesc_parent((const DasDesc*)pVar);
	if(pDim == NULL)
		return NULL;

	assert( DasDesc_type((const DasDesc*)pDim) == DASDESCTYPE_DIM);

	const char* sRole = NULL;
	for(size_t u = 0; u < DasDim_numVars(pDim); ++u){
		if(DasDim_varAt(pDim, u) == pVar){
			sRole = DasDim_roleAt(pDim, u);
			break;
		}
	}
	if(sRole == NULL){
		daserrf(PERR, "Couldn't find var 0x%" PRIxPTR " in dimension %s", (uintptr_t)pVar, DasDim_name(pDim));
		return NULL;
	}

	/* First see if the variable map has a name for this item */
	const var_name_map_t* pIter = pMap;

	while((pIter != NULL)&&(pIter->sOutName[0] != '\0')){
		if((strcmp(pIter->sDimName, DasDim_name(pDim)) == 0)&&
		   (strcmp(pIter->sVarRole, sRole) == 0)&&
		   ((pIter->nPktId == 0)||(nPktId < 1)||(pIter->nPktId == nPktId))
		){

			/*
			if(pIter->sOldCdfName[0] != '\0'){
				const char* sPropVal = DasDesc_val((const DasDesc*)pVar, "cdfName");
				if( (sPropVal != NULL )&&( strcmp(pIter->sOldCdfName, sPropVal) == 0) ) {
					daslog_infof("Mapping variable %s %s:%s [%s] -to-> %s",
						(pIter->nPktId == 0) ? "for all packets with" : "for matching packet IDs",
						pIter->sDimName, pIter->sVarRole, pIter->sOldCdfName, pIter->sOutName
					);
					return pIter->sOutName;
				}
			}
			else{
			*/

			if(pIter->nPktId > 0)
				daslog_infof("For dataset ID %02d, mapping \"%s:%s\" -to-> \"%s\"",
					nPktId, pIter->sDimName, pIter->sVarRole, pIter->sOutName
				);
			else
				daslog_infof("For all datasets, mapping  \"%s:%s\" -to-> \"%s\"",
					pIter->sDimName, pIter->sVarRole, pIter->sOutName
				);
			return pIter->sOutName;

			/*}*/
		}
		++pIter;
	}

	/* That was a flop. See if the variable (or it's dimension) have 
	   a cdfName property, if so, use that for the matching source */
	const char* sPropVal = DasDesc_val((const DasDesc*)pVar, "cdfName");
	if(sPropVal == NULL) 
		return NULL;

	pIter = pMap;
	while((pIter != NULL)&&(pIter->sOutName[0] != '\0')){

		/* Here dim-name is over-ridden to hold the cdfName if the that was used in
		   the mapping read from disk */
		if(strcmp(pIter->sDimName, sPropVal) == 0){
			daslog_infof("Mapping variable name %s to %s", sPropVal, pIter->sDimName);
			return pIter->sOutName;
		}
		++pIter;
	}
	daslog_debugf("No remapping for var: %s:%s", DasDim_name(pDim), sRole);
	return NULL;
}

/* ************************************************************************* */

struct context {
	bool bCompress;
	bool bIstp;         /* output some ITSP metadata (or don't) */
	bool bKeepLower;    /* keep lower-case properties in the global area */
	bool bCleanUp;      /* remove output that has no record varying data */
	uint64_t nRecsOut;  /* Track how many record varying rows were written */
	size_t uFlushSz;    /* How big to let internal memory grow before a CDF flush */
	CDFid nCdfId;
	char* sTpltFile;    /* An empty template CDF to put data in */
	char* sWriteTo;
	const char* sGlobAttr;    /* A string of global attributes to apply */
	var_name_map_t* pVarMap;  /* For filtering/renaming variables on write */
	bool bFilterVars;

	/* Output attribute renames from --prop-map, applied at every attribute write */
	struct { char sFrom[64]; char sTo[64]; } aAttrMap[DASCDF_MAX_ATTR_MAP];
	int nAttrMap;

	/* DasTime dtBeg; */      /* Start point for initial query, if known */
	/* double rInterval; */   /* Size of original query, if known */
};

#define Ctx_hasTplt( P ) (P->sTpltFile[0] != '\0')

/* The name an attribute is written under, after --prop-map */
static const char* _mapAttr(const struct context* pCtx, const char* sName)
{
	for(int i = 0; i < pCtx->nAttrMap; ++i)
		if(strcmp(pCtx->aAttrMap[i].sFrom, sName) == 0)
			return pCtx->aAttrMap[i].sTo;
	return sName;
}

/* "FROM:TO,FROM:TO" into the context's rename table */
static das_errcode _parseAttrMap(struct context* pCtx, const char* sMap)
{
	pCtx->nAttrMap = 0;
	if((sMap == NULL)||(sMap[0] == '\0')) return DAS_OKAY;

	char sBuf[512] = {'\0'};
	strncpy(sBuf, sMap, 511);
	for(char* sPair = strtok(sBuf, ","); sPair != NULL; sPair = strtok(NULL, ",")){
		char* sColon = strchr(sPair, ':');
		if((sColon == NULL)||(sColon == sPair)||(sColon[1] == '\0'))
			return daserrf(PERR, "Expected FROM:TO in --prop-map, got '%s'", sPair);
		if(pCtx->nAttrMap >= DASCDF_MAX_ATTR_MAP)
			return daserrf(PERR, "More than %d --prop-map entries", DASCDF_MAX_ATTR_MAP);
		*sColon = '\0';
		strncpy(pCtx->aAttrMap[pCtx->nAttrMap].sFrom, sPair, 63);
		strncpy(pCtx->aAttrMap[pCtx->nAttrMap].sTo, sColon + 1, 63);
		++(pCtx->nAttrMap);
	}
	return DAS_OKAY;
}

/* sending CDF message to the log ****************************************** */

bool _cdfOkayish(CDFstatus iStatus){
	char sMsg[CDF_ERRTEXT_LEN+1];

	/* Wrapper should have prevented this, but in case it's called directly */
	if(iStatus == CDF_OK)
		return true;

	CDFgetStatusText(iStatus, sMsg);

	if(iStatus < CDF_WARN){	
		daslog_errorf("from cdflib, %s", sMsg);
		return false;
	}

	if(iStatus < CDF_OK) 
		daslog_warnf("from cdflib, %s", sMsg);
  	
  	else if(iStatus > CDF_OK)
		daslog_infof("from cdflib, %s", sMsg);

	return true;
}

/* Use a macro to avoid unnecessary functions calls that slow the program */
#define CDF_MAD( SOME_CDF_FUNC ) ( ((iStatus = (SOME_CDF_FUNC) ) != CDF_OK) && (!_cdfOkayish(iStatus)) )


/* ************************************************************************* */
/* Converting Das Properties to CDF properties */

/* Buffers for property conversion */

#define PROP_XFORM_SZ 65536  /* 64K */

uint8_t g_propBuf[PROP_XFORM_SZ];

const char* DasProp_cdfName(const DasProp* pProp)
{
	/* Translate some of the common das property names to CDF names */
	const char* sName = DasProp_name(pProp);

	if(strcmp(sName, "label"      ) == 0) return "LABLAXIS";
	if(strcmp(sName, "description") == 0) return "FIELDNAM";  /* Common das2 property */
	if(strcmp(sName, "title"      ) == 0) return "FIELDNAM";
	if(strcmp(sName, "summary"    ) == 0) return "CATDESC";
	if(strcmp(sName, "info"       ) == 0) return "VAR_NOTES";
	if(strcmp(sName, "notes"      ) == 0) return "VAR_NOTES";

	if(strcmp(sName, "frame"      ) == 0) return "FRAME_NAME";

	if(strcmp(sName, "fill"       ) == 0) return "FILLVAL";
	if(strcmp(sName, "format"     ) == 0) return "FORMAT";
	if(strcmp(sName, "info"       ) == 0) return "VAR_NOTES";
	
	if(strcmp(sName, "nominalMin" ) == 0) return "LIMITS_NOMINAL_MIN";
	if(strcmp(sName, "nominalMax" ) == 0) return "LIMITS_NOMINAL_MAX";
	if(strcmp(sName, "scaleMin"   ) == 0) return "SCALEMIN";
	if(strcmp(sName, "scaleMax"   ) == 0) return "SCALEMAX";
	if(strcmp(sName, "scaleType"  ) == 0) return "SCALETYP";
	if(strcmp(sName, "avgType"    ) == 0) return "AVG_TYPE";
	
	if(strcmp(sName, "validMin"   ) == 0) return "VALIDMIN";
	if(strcmp(sName, "validMax"   ) == 0) return "VALIDMAX";
	if(strcmp(sName, "warnMin"    ) == 0) return "LIMITS_WARN_MIN";
	if(strcmp(sName, "warnMax"    ) == 0) return "LIMITS_WARN_MAX";

	if(strcmp(sName, "calType"    ) == 0) return "CAL_METHOD";
	if(strcmp(sName, "calInfo"    ) == 0) return "CAL_DESCRIPTION";
	if(strcmp(sName, "calSource"  ) == 0) return "CAL_REFERENCE";
	if(strcmp(sName, "calSrcDate" ) == 0) return "CAL_REF_DATE";
	
	/* compLabel is dead: das3_cdf reads per-component labels from label= on
	   the variable now.  Eaten rather than passed through so a legacy stream
	   does not grow a stray non-ISTP attribute, but see the warning in
	   makeCompLabels() -- silently dropping it would hide the migration. */
	if(strcmp(sName, "compLabel") == 0) return NULL;

	/* varType is written as VAR_TYPE by writeVarProps, with its value
	   translated, not passed through here */
	if(strcmp(sName, "varType") == 0) return NULL;

	return sName;
}

const char* DasProp_cdfGlobalName(const DasProp* pProp)
{
	/* Make sure some common variable property names are not used in 
	   the global section, since CDF has only one property namespace */
	const char* sName = DasProp_name(pProp);

	/* Converts some das dataset level properties to CDF global names */
	if(strcmp(sName, "summary"           ) == 0) return "TEXT";
	if(strcmp(sName, "info"              ) == 0) return "TEXT";
	if(strcmp(sName, "title"             ) == 0) return "TITLE";
	if(strcmp(sName, "label"             ) == 0) return "TITLE";

	/* Otherwise, just make sure we don't accidentally step on variable attributes */
	if(strcmp(sName, "CATDESC"           ) == 0) return "G_CATDESC";
	if(strcmp(sName, "FILLVAL"           ) == 0) return "G_FILLVAL";
	if(strcmp(sName, "FORMAT"            ) == 0) return "G_FORMAT";
	if(strcmp(sName, "VAR_NOTES"         ) == 0) return "G_VAR_NOTES";
	if(strcmp(sName, "LABLAXIS"          ) == 0) return "G_LABLAXIS";
	if(strcmp(sName, "LIMITS_NOMINAL_MIN") == 0) return "G_LIMITS_NOMINAL_MIN";
	if(strcmp(sName, "LIMITS_NOMINAL_MAX") == 0) return "G_LIMITS_NOMINAL_MAX";
	if(strcmp(sName, "SCALEMIN"          ) == 0) return "G_SCALEMIN";
	if(strcmp(sName, "SCALEMAX"          ) == 0) return "G_SCALEMAX";
	if(strcmp(sName, "SCALETYP"          ) == 0) return "G_SCALETYP";
	if(strcmp(sName, "AVG_TYPE"          ) == 0) return "G_AVG_TYPE";
	if(strcmp(sName, "VAR_NOTES"         ) == 0) return "G_VAR_NOTES";
	if(strcmp(sName, "FIELDNAM"          ) == 0) return "G_FIELDNAM";
	if(strcmp(sName, "VALIDMIN"          ) == 0) return "G_VALIDMIN";
	if(strcmp(sName, "VALIDMAX"          ) == 0) return "G_VALIDMAX";
	if(strcmp(sName, "LIMITS_WARN_MIN"   ) == 0) return "G_LIMITS_WARN_MIN";
	if(strcmp(sName, "LIMITS_WARN_MAX"   ) == 0) return "G_LIMITS_WARN_MAX";

	return sName;
}


/* Get the number of entries for a property.  Only global properties are
   allowed to have multiple entries.  Typically only string data are 
   allowed to have entries.  We'll interpret this to be 1 except for long
   string values.  In that case each blank line will be interpreted to 
   start a new entry.
 */
long DasProp_cdfEntries(const DasProp* pProp)
{
	if(! DasProp_isType(pProp, DASPROP_STRING))
		return 1;

	/* Count separators.  If sep is just '\0' then return 1. */
	char cSep = DasProp_sep(pProp);
	if(cSep == '\0')
		return 1;
	
	/* One more entry than separators, unless the value ends on a separator
	   (a legal spelling, see examples/ex22) or is empty */
	long nEntries = 1;
	const char* pRead = DasProp_value(pProp);
	char cLast = '\0';
	while(*pRead != '\0'){
		if(*pRead == cSep) ++nEntries;
		cLast = *pRead;
		++pRead;
	}
	if((cLast == cSep)||(cLast == '\0')) --nEntries;
	return nEntries;
}

long DasProp_cdfType(const DasProp* pProp)
{
	uint8_t uType = DasProp_type(pProp) & DASPROP_TYPE_MASK;
	switch(uType){
	case DASPROP_STRING: return CDF_CHAR;

	/* Properties don't have fill, so an unsigned byte works */
	case DASPROP_BOOL:   return CDF_UINT1;

	case DASPROP_INT:    return CDF_INT8; /* just to be safe */
	case DASPROP_REAL:   return CDF_DOUBLE;
	case DASPROP_DATETIME: return CDF_TIME_TT2000;
	default:
		assert(false);  /* Detects das2C lib changes */
	}
	return 0;
}

/* Make logging output more readable */
const char* cdfTypeStr(long nCdfType){
	switch(nCdfType){
		case CDF_INT1:        return "CDF_INT1";
		case CDF_INT2:        return "CDF_INT2";
		case CDF_INT4:        return "CDF_INT4";
		case CDF_INT8:        return "CDF_INT8";
		case CDF_UINT1:       return "CDF_UINT1";
		case CDF_UINT2:       return "CDF_UINT2";
		case CDF_UINT4:       return "CDF_UINT4";
		case CDF_REAL4:       return "CDF_REAL4";
		case CDF_REAL8:       return "CDF_REAL8";
		case CDF_EPOCH:       return "CDF_EPOCH";	/* Standard style. */
		case CDF_EPOCH16:     return "CDF_EPOCH16";	/* Extended style. */
		/* One more style with leap seconds and J2000 base time. */
		case CDF_TIME_TT2000: return "CDF_TIME_TT2000";	
		case CDF_BYTE:        return "CDF_BYTE";   /* same as CDF_INT1 (signed) */
		case CDF_FLOAT:       return "CDF_FLOAT";  /* same as CDF_REAL4 */
		case CDF_DOUBLE:      return "CDF_DOUBLE"; /* same as CDF_REAL8 */
		case CDF_CHAR:        return "CDF_CHAR";  /* a "string" data type */
		case CDF_UCHAR:       return "CDF_UCHAR"; /* a "string" data type */
		default: return "CDF_UNKNOWN";
	}
}

#define AS_NATIVE false
#define AS_STRING true

long DasProp_cdfEntLen(const DasProp* pProp, long iEntry, bool bAsString)
{
	/* Non-strings only have one entry */
	if( (!bAsString) && (! DasProp_isType(pProp, DASPROP_STRING))){
		if(iEntry == 0)
			return DasProp_numItems(pProp);
		else
			return 0;
	}

	const char* pRead = DasProp_value(pProp);

	/* Strings that don't have a special separator only have one entry */
	char cSep = DasProp_sep(pProp);
	if(cSep == '\0'){
		if(iEntry == 0)
			return strlen(pRead);
		else
			return 0;
	}

	/* Get the length between separators */
	/* I am a multi-entry string, get the length form separator
	   iEntry, until iEntry + 1 */
	int iSep = 0;
	int iLastSepPos = -1;
	int i = 0;
	while(*pRead != '\0'){
		if(*pRead == cSep){
			if(iSep == iEntry){
				return i - iLastSepPos - 1;
			}
			++iSep;
			iLastSepPos = i;
		}
		++pRead;
		++i;
	}
	/* the last entry has no separator after it */
	if(iSep == iEntry)
		return i - iLastSepPos - 1;
	return 0;
}

/* Function is NOT MULTI-THREAD SAFE (not that we care here) */
void* DasProp_cdfValues(const DasProp* pProp){
	size_t uBufLen = 0;
	const char* sValue = NULL;

	uint8_t uType = (DasProp_type(pProp) & DASPROP_TYPE_MASK);
	
	switch(uType){

	/* For strings this is easy, others have to be parsed */
	case DASPROP_STRING:
		sValue = DasProp_value(pProp);
		if((sValue == NULL)||(sValue[0] == '\0'))
			sValue = " ";
		return (void*) sValue;

	/* Properties don't have fill, so an unsigned byte works */
	case DASPROP_BOOL:
		uBufLen = PROP_XFORM_SZ;
		if(DasProp_toBools(pProp, g_propBuf, uBufLen) < 1)
			return NULL;
		else
			return g_propBuf;

	case DASPROP_INT:
		uBufLen = PROP_XFORM_SZ / sizeof(int64_t);
		if(DasProp_toInts(pProp, (int64_t*)g_propBuf, uBufLen) < 1)
			return NULL;
		else
			return g_propBuf;

	case DASPROP_REAL:     
		uBufLen = PROP_XFORM_SZ / sizeof(double);
		if(DasProp_toDoubles(pProp, (double*)g_propBuf, uBufLen) < 1)
			return NULL;
		else
			return g_propBuf;
		
	case DASPROP_DATETIME:
		uBufLen = PROP_XFORM_SZ / sizeof(int64_t);
		if(DasProp_toTt2ks(pProp, (int64_t*)g_propBuf, uBufLen) < 1)
			return NULL;
		else
			return g_propBuf;
	default:
		assert(false); /* detect das2C library changes */
	}
	return NULL;
}

void* DasProp_cdfEntValue(const DasProp* pProp, long iEntry, bool bAsString){
	if( (!bAsString) && (! DasProp_isType(pProp, DASPROP_STRING))){
		if(iEntry == 0)
			return DasProp_cdfValues(pProp);
		else
			return NULL;
	}

	char cSep = DasProp_sep(pProp);
	if(cSep == '\0'){
		if(iEntry == 0)
			return (void*)DasProp_value(pProp);
		else
			return NULL;
	}

	/* Get the length between separators */
	/* I am a multi-entry string, get the length form separator
	   iEntry, until iEntry + 1 */
	const char* pRead = DasProp_value(pProp);
	const char* pEntry = NULL;
	int iSep = 0;
	int iLastSepPos = -1;
	int i = 0;
	while(*pRead != '\0'){
		if(*pRead == cSep){
			if(iSep == iEntry){
				pEntry = DasProp_value(pProp) + iLastSepPos + 1;
				return (void*)pEntry;
			}
			++iSep;
			iLastSepPos = i;
		}
		++pRead;
		++i;
	}
	/* the last entry has no separator after it */
	if((iSep == iEntry)&&(i > iLastSepPos + 1))
		return (void*)(DasProp_value(pProp) + iLastSepPos + 1);
	return NULL;
}

das_errcode writeGlobalProp(struct context* pCtx, const DasProp* pProp)
{	
	CDFstatus iStatus = CDF_OK; /* Also used by CDF_MAD macro */

	const char* sName = NULL;
	long iAttr = 0;
	long nType = 0;

	const char* sFilterOut[] = {
		"LABEL", "VAR_NOTES", "FIELDNAM", "CATDESC", NULL
	};

	long n = DasProp_cdfEntries(pProp);
	long nAttrType = 0;
	for(long iEntry = 0; iEntry < n; ++iEntry){

		sName = _mapAttr(pCtx, DasProp_cdfGlobalName(pProp));

		/* Prop filtering:
		    * If a prop doesn't start with a capitol letter ignore it
		if((strncmp(sName, "inst", 4) == 0)&&(sName[4] != '\0'))
			sName += 4;
		*/

		/* After the rename, so -p can promote a single property */
		if( !pCtx->bKeepLower && (sName[0] != toupper(sName[0]))
		    && (strncmp(sName, "spase", 5)!=0) ){
			daslog_debugf("Ignoring lower-case property '%s' in global area.", sName);
			return DAS_OKAY;
		}

		/* Some props just don't go in the global area */
		for(int j = 0; sFilterOut[j] != NULL; ++j){
			if(strcasecmp(sFilterOut[j], sName) == 0){
				daslog_debugf("Ignoring property %s is the global area", sName);
				return DAS_OKAY;
			}
		}
		if((strstr(sName, "ContactEmail") != NULL)||(strstr(sName, "ContactName") != NULL)){
			daslog_debugf("Ignoring property %s is the global area", sName);
			return DAS_OKAY;
		}

		/* CDF has a decent type system, but for some reason it's out of fashion
		   in 2024 to actually use it in the global area. (why?) To deal with
		   this, unless the --no-istp flag is set, just lose all the useful type
		   info in the global area. I guess end users can recover it... somehow. */
	
		/* Get attribute number or make a new. 
		   (why can't CDFlib use "const", is it really so hard?) */
		if((iAttr = CDFattrId(pCtx->nCdfId, sName)) <= 0){

			nType = DasProp_cdfType(pProp);
			if(pCtx->bIstp && (nType != CDF_CHAR))
				daslog_infof(
					"Global attribute %s (%s -> CDF_CHAR, use --no-istp to keep type info)",
					 sName, cdfTypeStr(nType)
				);
			else
				daslog_infof("Global attribute %s (%s)", sName, cdfTypeStr(nType));

			if(CDF_MAD(CDFcreateAttr(pCtx->nCdfId, sName, GLOBAL_SCOPE, &iAttr)))
				return PERR;
		}

		iStatus = CDFputAttrgEntry(
			pCtx->nCdfId, 
			iAttr,
			iEntry, 
			pCtx->bIstp ? CDF_CHAR : DasProp_cdfType(pProp),
			DasProp_cdfEntLen(pProp, iEntry, pCtx->bIstp),
			DasProp_cdfEntValue(pProp, iEntry, pCtx->bIstp)
		);
		
		if(!_cdfOkayish(iStatus))
			return PERR;
	}

	return DAS_OKAY;
}

/* Write a single-valued global string attribute */
das_errcode writeGlobalStrAttr(struct context* pCtx, const char* sKey, const char* sValue)
{
	sKey = _mapAttr(pCtx, sKey);
	long iAttr = 0;
	long iStatus = 0;  // needed by CDF_MAD macro

	if((sValue == NULL) || (sValue[0] == '\0'))
		sValue = " ";

	if((iAttr = CDFattrId(pCtx->nCdfId, sKey)) < 0){
		daslog_infof("Global attribute %s (CDF_CHAR)", sKey);
		if(CDF_MAD(CDFcreateAttr(pCtx->nCdfId, sKey, GLOBAL_SCOPE, &iAttr)))
			return PERR;
	}

	if(CDF_MAD(CDFputAttrgEntry(
		pCtx->nCdfId,
		iAttr,
		0L,
		CDF_CHAR,
		(long) strlen(sValue),
		(void*) sValue
	)))
		return PERR;
	else
		return DAS_OKAY;
}

das_errcode writeVarProp(struct context* pCtx, long iVarNum, const DasProp* pProp)
{
	CDFstatus iStatus; /* Used by CDF_MAD macro */

	const char* sName = _mapAttr(pCtx, DasProp_cdfName(pProp));

	/* If return null, the DasProp_cdfName ate the property */
	if(sName == NULL)
		return DAS_OKAY;

	long iAttr = CDFattrId(pCtx->nCdfId, sName);
	long nScope = 0L; /* from cdf.h, this is NO_SCOPE */
	if(iAttr >= 0){
		if(CDF_MAD(CDFgetAttrScope(pCtx->nCdfId, iAttr, &nScope)))
			return PERR;
		if(nScope != VARIABLE_SCOPE){
			return daserrf(PERR, 
				"CDF Limitiation: attribute name '%s' cannot be used for variables"
				" because it's already a global attribute.", sName
			);
		}
	}

	/* If the attribute doesn't exist in var scope, we'll need to create it first */
	if((iAttr < 0)){
		daslog_infof(
			"Auto variable attribute %s (%s)", sName, cdfTypeStr(DasProp_cdfType(pProp))
		);
		if(CDF_MAD(CDFcreateAttr(pCtx->nCdfId,sName,VARIABLE_SCOPE,&iAttr)))
			return PERR;
	}
	else{
		// But if it does exist and we're using a template, leave it alone
		if(Ctx_hasTplt(pCtx)){
			daslog_infof(
				"Reusing skeleton attribute value %s (%s)", sName, 
				cdfTypeStr(DasProp_cdfType(pProp))
			);
			return DAS_OKAY;
		}
	}

	/* Hook in spots for debugging */
	long nType = DasProp_cdfType(pProp);
	void* pVal = DasProp_cdfValues(pProp);

	/* Handle an asymmetry in CDF attributes */
	long nElements = DasProp_numItems(pProp);
	if(DasProp_cdfType(pProp) == CDF_CHAR)
		nElements = strlen(DasProp_cdfValues(pProp));

	daslog_debugf("New attribute entry for varible #%ld, %s (attrid: %ld attrtype %ld)",
		iVarNum, sName, iAttr, nType
	);

	if(CDF_MAD(CDFputAttrzEntry(
		pCtx->nCdfId, 
		iAttr,
		iVarNum,
		nType,
		nElements,
		pVal
	)))
		return PERR;

	return DAS_OKAY;
}

das_errcode writeVarStrAttr(
	struct context* pCtx, long iVarNum, const char* sAttrName, const char* sValue
){
	CDFstatus iStatus; /* Used by CDF_MAD macro */
	sAttrName = _mapAttr(pCtx, sAttrName);

	/* CDF doesn't like empty strings, and prefers a single space
	   instead of a zero length string */
	if((sValue == NULL)||(sValue[0] == '\0'))
		sValue = " "; 

	/* If the attribute doesn't exist, we'll need to create it first */
	long iAttr;
	if((iAttr = CDFattrId(pCtx->nCdfId, sAttrName)) < 0){
		daslog_infof("Auto variable attribute %s (%s)", sAttrName, cdfTypeStr(CDF_CHAR));
		if(CDF_MAD(CDFcreateAttr(pCtx->nCdfId, sAttrName, VARIABLE_SCOPE, &iAttr )))
			return PERR;
	}
	else{
		/* Though if it does exist and I'm working from a template, don't overwrite it */
		if(Ctx_hasTplt(pCtx)){
			daslog_infof("Reusing skeleton attribute value %s (%s)", sAttrName, cdfTypeStr(CDF_CHAR));
			return DAS_OKAY;
		}
	}

	daslog_debugf("Writing attribute %s (attrid: %ld attrtype:%ld) for variable #%ld", 
		sAttrName, iAttr, CDF_CHAR, iVarNum
	);

	if(CDF_MAD(CDFputAttrzEntry(
		pCtx->nCdfId,
		iAttr,
		iVarNum,
		CDF_CHAR, 
		(long) strlen(sValue),
		(void*)sValue
	)))
		return PERR;
	else
		return DAS_OKAY;
}

das_errcode writeVarAttr(
	struct context* pCtx, long iVarNum, const char* sAttrName, long nCdfType,
	const uint8_t* pValue
){
	CDFstatus iStatus; /* Used by CDF_MAD macro */
	sAttrName = _mapAttr(pCtx, sAttrName);

	if(pValue == NULL)
		return daserrf(PERR, "No fill value supplied");

	if((nCdfType == CDF_CHAR)||(nCdfType == CDF_UCHAR))
		return daserrf(PERR, "Call writeVarStrAttr for the string attribute '%s'", sAttrName);

	/* If the attribute doesn't exist, we'll need to create it first */
	long iAttr;
	if((iAttr = CDFattrId(pCtx->nCdfId, sAttrName)) < 0){
		if(CDF_MAD(CDFcreateAttr(pCtx->nCdfId, sAttrName, VARIABLE_SCOPE, &iAttr )))
			return PERR;
	}
	else{
		/* Though if it does exist and I'm working from a template, don't overwrite it */
		if(Ctx_hasTplt(pCtx)){
			daslog_infof("Reusing skeleton attribute value %s (%s)", sAttrName, cdfTypeStr(nCdfType));
			return DAS_OKAY;
		}
	}

	daslog_debugf("Writing attribute %s (attrid: %ld attrtype:%ld) for variable #%ld", 
		sAttrName, iAttr, nCdfType, iVarNum
	);

	if(CDF_MAD(CDFputAttrzEntry(
		pCtx->nCdfId,
		iAttr,
		iVarNum,
		nCdfType, 
		1L,
		(void*)pValue
	)))
		return PERR;
	else
		return DAS_OKAY;
}

/* ************************************************************************* */

das_errcode _addUserGAttrs(struct context* pCtx)
{
	/* This function assumes there are always at least 2 NULL bytes at the end 
	   of the string buffer.  It writes things that look like:

	   "key1=value1,key2=value2,key3=A value with,, a comma"

		
		Has a nice little feature in that double commas are an escape for a 
		single comma, and double == are an escape for a single =
	*/

	char aBuf[GATTR_BUF_SZ + 2] = {0};

	/* Copy in the pairs converting , to \0 and treating ,, as a comma escape 
	   this may make for invalid key=value pairs.  Don't care, that's for the
	   next stage to handle.
	 */
	size_t nPairs = 0;
	const char* pIn0 = pCtx->sGlobAttr;
	const char* pIn  = pCtx->sGlobAttr;

	if((*pIn == ',')||(*pIn == '='))
		return daserrf(PERR, "Global attribute string malformed, starts without a value.");

	char* pOut = aBuf;
	while((*pIn != '\0')&&((pIn - pIn0) < (GATTR_BUF_SZ - 1) )){
		if(*pIn == ','){
			if(*(pIn+1) == ','){  /* Just a comma escape, skip it */
				++pIn;
				*pOut = *pIn;
			}
			else{
				*pOut = '\f';  /* Switch to form feed so text with commas work */
			}
		}
		else if(*pIn == '='){
			if(*(pIn+1) == '='){  /* Just an equals escape, skip it */
				++pIn;
				*pOut = *pIn;
			}
			else{
				*pOut = '\v';  /* Switch to a vertical tab so that text with equals work */
			}
		}
		else{
			*pOut = *pIn;
		}
		++pOut;
		++pIn;
	}

	/* now process the key1 \v value1 \f key2 \v value2 string */
	char* pBeg = aBuf;
	char* pEnd = aBuf;
	char* pEq = NULL;
	while(*pBeg != '\0'){
		++pEnd;

		if(*pEnd == '\0' || *pEnd == '\f'){
			*pEnd = '\0';

			pEq = strchr(pBeg, '\v');
			if( (pEq == NULL)||((pEnd - pBeg) < 3)||(pEq == pBeg)||(pEq == (pEnd - 1)))
				return daserrf(PERR, "Invalid global attribute key=value pair: '%s'", pBeg);
			
			*pEq = '\0';
			++pEq;

			if(writeGlobalStrAttr(pCtx, pBeg, pEq) != DAS_OKAY)
				return PERR;

			++pEnd;      // go to beginning of next item
			pBeg = pEnd;
		}
	}

	return DAS_OKAY;
}

/* ************************************************************************* */

/* Properties a stream writer sends to this program rather than to the CDF:
   they steer the output and are not copied into it as attributes */
static bool _isCdfControl(const char* sName)
{
	return (strcmp(sName, "cdfName") == 0)||(strcmp(sName, "cdfCharLen") == 0);
}

das_errcode onStream(DasStream* pSd, void* pUser){
	struct context* pCtx = (struct context*)pUser;

	daslog_infof("Writing to: %s", pCtx->sWriteTo);

	CDFstatus iStatus = CDF_OK; /* needed by the _OK() macro */ 

	/* CDF irritating oddity, halt the file name at the dot */
	char* pDot = strrchr(pCtx->sWriteTo, '.');
	
	/* Open the file since we have something to write */
	if(Ctx_hasTplt(pCtx)){
		/* Copy in skeleton and open that or... */
#ifndef _WIN32		
		if(!dasfs_copyFile(pCtx->sTpltFile, pCtx->sWriteTo, NEW_FILE_MODE)){
#else
		if(!dasfs_copyFile(pCtx->sTpltFile, pCtx->sWriteTo)){
#endif
			daserrf(PERR, "Couldn't open copy '%s' --to--> '%s'", 
				pCtx->sTpltFile, pCtx->sWriteTo
			);
			return PERR;
		}

		if(pDot != NULL) *pDot = '\0';

		if(CDF_MAD( CDFopenCDF(pCtx->sWriteTo, &(pCtx->nCdfId))) ){
			*pDot = '.'; /* Convert back */
			return daserrf(PERR, "Couldn't open CDF file '%s'", pCtx->sWriteTo);
		}
	}
	else{
		/* Create a new file */
		if(pDot != NULL) *pDot = '\0';

		if(CDF_MAD( CDFcreateCDF(pCtx->sWriteTo, &(pCtx->nCdfId)) ) ){
			*pDot = '.'; /* Convert back */
			return daserrf(PERR, "Couldn't open CDF file '%s'", pCtx->sWriteTo);
		}
	}

	/* Add any user specified global attributes first, so that file order
	   can be preserved for PDS compliance.  Re-apply at the end incase
	   in main() any were overwritten */
	if(_addUserGAttrs(pCtx) != DAS_OKAY)
		return PERR;

	if(pDot != NULL) *pDot = '.';  /* Put our damn dot back */

	if(pCtx->bIstp){

		/* Let the caller handle this...
		if(!DasDesc_has((DasDesc*)pSd, "Data_version"))
			DasDesc_setValInt((DasDesc*)pSd, "Data_version", 1);
		*/

		if(!DasDesc_has((DasDesc*)pSd, "Generation_date")){
			DasTime dt;
			DasTime_now(&dt);
			char sTime[32] = {'\0'};
			snprintf(sTime, 31, "%04d%02d%02d", dt.year, dt.month, dt.mday);
		}
	}

	/* We have the file, run in our properties */
	size_t uProps = DasDesc_numProps((DasDesc*)pSd);
	for(size_t u = 0; u < uProps; ++u){
		const DasProp* pProp = DasDesc_propAt((DasDesc*)pSd, u);
		if(pProp == NULL) continue;

		/* Some properties are meta-data controllers */
		if(_isCdfControl(DasProp_name(pProp)))
			continue;

		if(writeGlobalProp(pCtx, pProp) != DAS_OKAY)
			return PERR;
	}

	return DAS_OKAY;
}

/* ************************************************************************* */
/* Dependency Solver:
   
   ISTP CDFs like to associate one physical dimension with one array index, and 
   even one plot axis.  In fact it's one of their defining limitations. Das3
   datasets do not fall into this trap, and instead de-couple array indexes from
   both physical dimensions and plotting axes. But CDFs are the "law of the land".
   So, to try and live within ISTP constraints, we have... The Dependency Solver.
   --cwp

   Guiding principles:

      1. There must be one dependency for each index (aka array dimension)

      2. Associate a different physDim with each dependency.

      3. Choose time before other physDims if it's an option.

      4. Only point variables and point offsets may be selected as dependencies.

   Example, Rank 3 MARSIS Sounder Data (ignoring light time for signal bounce):

     Dimension      Role     Index Map  Type
     ---------   ---------   ---------  ----
     time        reference    0  -  -   Ary
     time        offset       -  0      Seq
     altitude    reference    0  -  -   Ary
     altitude    offset       -  -  0   Seq
     frequency   center       -  0  -   Seq

   Now sort the data from lowest used index to highest.  When two variables
   have the same sort order, decide based on the dimension name, but don't
   reuse a dimension name unless there is no other choice.

	  Dimension      Role     Index Map  Type
     ---------   ---------   ---------  ----
     time        reference    0  -  -   Ary   --> Depend 0
     altitude    reference    0  -  -   Ary
     frequency   center       -  0  -   Seq   --> Depend 1
     time        offset       -  0  -   Seq
     altitude    offset       -  -  0   Seq   --> Depend 2
     
   Next, check for variable un-rolling.  Variables can only be unrolled if:

      1. It is a depend > 0
      2. You find a reference and offset pair in the same dimension.
      3. It's partner is not already marked as a depend

	After collapse we get this:

	  Dimension      Role     Index Map  Type
     ---------   ---------   ---------  ----
     time        reference    0  -  -   Ary   --> Depend 0
     frequency   center       -  0  -   Seq   --> Depend 1
     time        offset       -  0  -   Seq
     altitude    center       0  -  0   BinOp --> Depend 2 (has Depend 0)

	After collapse, generate the corresponding CDF variables.
*/

/* Default sort order for dimensions */

struct dep_dim_weight {
	const char* sDim;
	bool bUsed;
};

struct dep_dim_weight g_weights[] = {
	{"time", false},      {"altitude", false}, 
	{"frequency", false}, {"energy", false}, 
	{"", false}
};

void _resetWeights(){
	struct dep_dim_weight* pWeight = g_weights;

	while(pWeight->sDim[0] != '\0'){
		pWeight->bUsed = false;
		++pWeight;
	}
}

typedef struct cdf_var_info {
	bool bCoord;                 /* True if this is a coordinate */
	int iDep;                    /* The dependency this satisfies (if any) */
	char sDim[DASID_SZ]; /* The generic name of the dim */
	DasDim* pDim;                /* the associated physical dimension */
	char sRole[DASDIM_ROLE_SZ];  /* It's role in the physical dimension */
	DasVar* pVar;                /* The actual dasvar */
	int iMaxIdx;                 /* The maximum valid external index for this var */
	ptrdiff_t aVarShape[DASIDX_MAX];    /* This var's overall dataset shape */
	char sCdfName[DASID_SZ];  /* The name this variable has in the CDF */
	size_t uOrder;               /* Position before sorting, the last tie breaker */
} VarInfo;

/* The CDFid of the variable is saved as the value of the DasVar user pointer
   (basically an integer is saved in a pointer)
*/

VarInfo* VarInfoAry_getDepN(VarInfo* pList, size_t uLen, int iDep)
{
	for(size_t u = 0; u < uLen; ++u){
		if((pList + u)->iDep == iDep)
			return (pList + u);
	}
	return NULL;
}

VarInfo* VarInfoAry_getByRole(
	VarInfo* pList, size_t uLen, const DasDim* pDim, const char* sRole
){
	for(size_t u = 0; u < uLen; ++u){
		if(((pList+u)->pDim == pDim) && (strcmp((pList+u)->sRole, sRole) == 0))
			return (pList + u);
	}
	return NULL;
}

int _maxIndex(const ptrdiff_t* pShape){ /* Implicit length DASIDX_MAX */
	int iMaxIndex = -1;
	for(int i = 0; i < DASIDX_MAX; ++i)
		if(pShape[i] != DASIDX_UNUSED) iMaxIndex = i;
	assert(iMaxIndex >= 0);
	return iMaxIndex;
}

int _usedIndexes(const ptrdiff_t* pShape){ /* Implicit length DASIDX_MAX */
	int nUsed = 0;
	for(int i = 0; i < DASIDX_MAX; ++i)
		if(pShape[i] >= 0) ++nUsed;
	return nUsed;
}

int cdf_var_info_cmp(const void* vpVi1, const void* vpVi2)
{
	const VarInfo* pVi1 = (const VarInfo*)vpVi1;
	const VarInfo* pVi2 = (const VarInfo*)vpVi2;
	
	int nMax1 = _maxIndex(pVi1->aVarShape);
	int nMax2 = _maxIndex(pVi2->aVarShape);

	if(nMax1 != nMax2)
		return (nMax1 > nMax2) ? 1 : -1;  /* lowest max index is first */
	
	/* Have to resolve two matching at once */
	const char* sDim1 = pVi1->sDim;
	const char* sDim2 = pVi2->sDim;

	struct dep_dim_weight* pWeight = g_weights;

	while(pWeight->sDim[0] != '\0'){
		if(pWeight->bUsed){
			++pWeight;
			continue;
		}

		bool bDim1Match = (strcmp(sDim1, pWeight->sDim) == 0);
		bool bDim2Match = (strcmp(sDim2, pWeight->sDim) == 0);

		if(bDim1Match != bDim2Match){
			if(bDim1Match) return -1;  /* Put matches first */
			else return 1;
			pWeight->bUsed = true;
		}
		++pWeight;
	}

	/* Same max index and both (or neither) match a preferred axis 
	   go with the one with the fewest number of used indexes */
	int nUsed1 = _usedIndexes(pVi1->aVarShape);
	int nUsed2 = _usedIndexes(pVi2->aVarShape);

	if( nUsed1 != nUsed2)
		return (nUsed1 > nUsed2) ? 1 : -1; /* lest number of used indexes is first */

	/* Heck I don't know at this point, keep the dataset's order.  qsort isn't
	   stable everywhere: glibc's usually is, MSVC's is not. */
	if(pVi1->uOrder != pVi2->uOrder)
		return (pVi1->uOrder > pVi2->uOrder) ? 1 : -1;
	return 0;
}

bool _isUsed(const char* sDim, const char** pUsedDims, size_t uLen){
	for(size_t u = 0; u < uLen; ++u){
		if(pUsedDims[u] == 0) 
			break;
		if(strcasecmp(sDim, pUsedDims[u]) == 0)
			return true;
	}	
	
	return false;
}

int _markUsed(const char* sDim, const char** pUsedDims, size_t uLen){
	if(_isUsed(sDim, pUsedDims, uLen))
		return DAS_OKAY;

	for(size_t u = 0; u < uLen; ++u){
		if(pUsedDims[u] == 0){
			pUsedDims[u] = sDim;
			return DAS_OKAY;
		}
	}

	return daserrf(PERR, "No slots available to store usage of dimension %s"
		" as a coordinate dependency.", sDim);
}


VarInfo* solveDepends(DasDs* pDs, size_t* pNumCoords)
{
	ptrdiff_t aDsShape[DASIDX_MAX] = DASIDX_INIT_UNUSED;
	int nDsRank = DasDs_shape(pDs, aDsShape);

	/* (1) Gather the array shapes ************* */

	size_t uD, uCoordDims = DasDs_numDims(pDs, DASDIMTYPE_COORD);
	size_t uExtra = 0;
	size_t uCoords = 0;
	for(uD = 0; uD < uCoordDims; ++uD){	
		DasDim* pDim = DasDs_dimAt(pDs, uD, DASDIMTYPE_COORD);
		uCoords += DasDim_numVars(pDim);
		if(DasDim_var(pDim, DASDIM_ROLE_REF) &&
			DasDim_var(pDim, DASDIM_ROLE_OFFSET) &&
			! DasDim_var(pDim, DASDIM_ROLE_CENTER)
		)
			++uExtra; /* Make space for binary vars we might create */
	}

	VarInfo* aVarInfo = (VarInfo*) calloc(uCoords + uExtra, sizeof(VarInfo));

	size_t uInfos = 0;
	for(uD = 0; uD < uCoordDims; ++uD){
		DasDim* pDim = (DasDim*)DasDs_dimAt(pDs, uD, DASDIMTYPE_COORD);
			
		size_t uVars = DasDim_numVars(pDim);
		for(size_t uV = 0; uV < uVars; ++uV){

			VarInfo* pVi = aVarInfo + uInfos;
			pVi->bCoord = true;
			pVi->iDep = -1; /* not assigned to a dim yet */
			pVi->pDim = pDim;
			pVi->pVar = (DasVar*)DasDim_varAt(pDim, uV);
			strncpy(pVi->sDim, DasDim_physDim(pDim), DASID_SZ-1);
			const char* sRole = DasDim_roleAt(pDim, uV);
			if(sRole!=NULL)
			strncpy(pVi->sRole, sRole, DASDIM_ROLE_SZ-1);

			DasVar_shape(pVi->pVar, pVi->aVarShape);
			pVi->iMaxIdx = _maxIndex(pVi->aVarShape);
			pVi->uOrder = uInfos;

			++uInfos;
		}
	}

	/* (2) sort them by least to highest max index then by named dimensions */
	_resetWeights();
	qsort(aVarInfo, uInfos, sizeof(VarInfo), cdf_var_info_cmp);

	/* (3) Assign variables as dependencies. As each physdim is mentioned, 
	       try not to use it again unless you have nothing else */
	const char* aUsedDims[DASIDX_MAX] = {0};
	int nAssigned = 0;
	bool bDepAssigned = false;
	for(int iDep = 0; iDep < nDsRank; ++iDep){

		/* Try initially for a new dimension */
		bDepAssigned = false;
		for(size_t u = 0; u < uInfos; ++u){
			if(aVarInfo[u].iMaxIdx != iDep) continue;  /* max idx must match */

			if(! _isUsed(aVarInfo[u].sDim, aUsedDims, DASIDX_MAX)){
				aVarInfo[u].iDep = iDep;   /* This var is now a dependency */
				aUsedDims[iDep] = aVarInfo[u].sDim;
				_markUsed(aVarInfo[u].sDim, aUsedDims, DASIDX_MAX);
				bDepAssigned = true;
				break;
			}
		}

		/* didn't work, going to have to recycle something else like an offset,
		   just take the first one in sort order from above */
		if(!bDepAssigned){
			for(size_t u = 0; u < uInfos; ++u){
				if(aVarInfo[u].iMaxIdx != iDep) continue;  /* max idx must match */
				aVarInfo[u].iDep = iDep;
				_markUsed(aVarInfo[u].sDim, aUsedDims, DASIDX_MAX);
				bDepAssigned = true;
				break;
			}
		}

		if(!bDepAssigned){
			daslog_warnf("Could not assign DEPEND_%d for dataset '%s' in group '%s'.", 
				iDep, DasDs_name(pDs), DasDs_group(pDs)
			);
		}
		else{
			++nAssigned;
		}
	}

	if(nAssigned != nDsRank){
		daserrf(PERR, "Dataset not convertable to CDF.  The dataset "
			"is rank %d, but it only has %d unique coordinate variables.",
			nDsRank, nAssigned
		);
		return NULL;
	}

	/* (4) Substitute unrolled reference + offset variables */

	/* Skip this.  CDF likes to have lot's of little arrays marking
	   each array dimension.  It doesn't have a concept of 
	   DEPEND_1_AND_2 (aka 2 deps satisfied at once )

	for(int iDep = 1; iDep < nDsRank; ++iDep){
		VarInfo* pViOff = VarInfoAry_getDepN(aVarInfo, uInfos, iDep);
		assert(pViOff != NULL);

		if(strcmp(pViOff->sRole, DASDIM_ROLE_OFFSET) != 0)
			continue;

		/ * We want the associated reference... * /
		VarInfo* pViRef = VarInfoAry_getByRole(aVarInfo, uInfos, pViOff->pDim, DASDIM_ROLE_REF);

		/ * ... but skip creation if a center var already exists * /
		VarInfo* pViCent = VarInfoAry_getByRole(aVarInfo, uInfos, pViOff->pDim, DASDIM_ROLE_CENTER);

		if((pViRef == NULL)||(pViCent != NULL))
			continue;
		
		/ * Make a new variable combining the reference and the offset and
		   substitute this in for the dependency IF we aren't time. * /
		VarInfo* pViNew = (aVarInfo + uInfos);
		pViNew->bCoord = true;
		pViNew->pVar = new_DasVarBinary(DASDIM_ROLE_CENTER, pViRef->pVar, "+", pViOff->pVar);
		
		/ * Give the new var to the dimension * /
		DasDim_addVar(pViOff->pDim, DASDIM_ROLE_CENTER, pViNew->pVar);
		pViNew->pDim = pViOff->pDim;
		
		strncpy(pViNew->sDim,  pViOff->sDim, DASID_SZ - 1);
		strncpy(pViNew->sRole, DASDIM_ROLE_CENTER, DASDIM_ROLE_SZ - 1);

		DasVar_shape(pViNew->pVar, pViNew->aVarShape);
		pViNew->iMaxIdx = _maxIndex(pViNew->aVarShape);


		pViNew->iDep = pViOff->iDep;  / * Give dep role to new variable * /
		pViOff->iDep = -1; 
		++uInfos;
	}

	*/

	*pNumCoords = uInfos;
	return aVarInfo;
}

/* ************************************************************************* */
/* Converting DasVars to CDF Vars */

/* Components per item: the product of the internal extents, 1 for a scalar
   or a byte run.  This is the length of the one CDF dimension a composite's
   internal shape collapses to. */
long DasVar_cdfNumComps(const DasVar* pVar)
{
	if(DasVar_vt(pVar) != DASVT_COMP) return 1;
	ptrdiff_t aIntr[DASIDX_MAX] = {0};
	int nIntrRank = DasVar_intrShape(pVar, aIntr);
	long nComps = 1;
	for(int i = 0; i < nIntrRank; ++i)
		if(aIntr[i] > 1) nComps *= aIntr[i];
	return nComps;
}

/* Does this variable carry named components?

   DASVT_COMP is the whole family: vectors, positions, rotations, complex
   pairs and plain runs alike.  Every one of them gets a LABL_PTR naming its
   components, since a CDF reader has no other way to tell a component axis
   from a two-bin coordinate.  Frames and per-component units are separate
   questions and are asked of the form. */
bool DasVar_cdfHasComps(const DasVar* pVar)
{
	/* A one-component composite (a lone x of a vector, an anode table that
	   is only the theta of a direction) is written as a plain CDF variable:
	   a LABL_PTR or REPRESENTATION would claim its real index is a component
	   axis.  Its form still goes out as attributes, see writeVarProps(). */
	return DasVar_cdfNumComps(pVar) > 1;
}

long DasVar_cdfType(const DasVar* pVar)
{

	/* WARNING: Update if das_val_type_e changes */
	static const long aCdfType[] = {
		0,         /* DASVT_NULL     = 0 */
		CDF_UINT1, /* DASVT_UBYTE    = 1 */ 
		CDF_INT1,  /* DASVT_BYTE     = 2 */
		CDF_UINT2, /* DASVT_USHORT   = 3 */
		CDF_INT2,  /* DASVT_SHORT    = 4 */
		CDF_UINT4, /* DASVT_UINT     = 5 */
		CDF_INT4,  /* DASVT_INT      = 6 */
		0,         /* DASVT_ULONG    = 7 */  /* CDF doesn't have this */
		CDF_INT8,  /* DASVT_LONG     = 8 */
		CDF_REAL4, /* DASVT_FLOAT    = 9 */
		CDF_REAL8, /* DASVT_DOUBLE   = 10 */
		CDF_TIME_TT2000, /* DASVT_TIME = 11 */
		0,         /* DASVT_INDEX    = 12 */
		CDF_UCHAR, /* DASVT_TEXT     = 13 */
		0,         /* (free)     = 14 */
		CDF_UINT1, /* DASVT_BYTESEQ  = 15 */
		0,         /* DASVT_COMP= 16 */
	};

	/* All calendar times will be converted to TT2000 by the CDF writer */
	if(DasUnits_isTimePoint(DasVar_units(pVar)))
		return CDF_TIME_TT2000;
	
	/* Text is stored as unsigned bytes, but it is a CDF string, not a run of
	   CDF_UINT1 */
	if(DasVar_vt(pVar) == DASVT_TEXT)
		return CDF_CHAR;

	/* For other variables, we want the underlying type.  Element types stop at
	   DASET_TIME, the guard is for the day that stops being true. */
	das_et et = DasVar_et(pVar);
	if((size_t)et >= sizeof(aCdfType)/sizeof(aCdfType[0])) return 0;
	return aCdfType[et];
}

/* Make a simple name for a variable */
const char* DasVar_cdfName(
	DasDim* pDim, const DasVar* pVar, char* sBuf, size_t uBufLen,
	var_name_map_t* pMap, int nPktId
){
	assert(uBufLen > 8);

	memset(sBuf, 0, uBufLen);

	const char* sRole = DasVar_role(pVar);
	if(sRole == NULL){
		daserrf(PERR, "Couldn't find var 0x%" PRIxPTR " in dimension %s", (uintptr_t)pVar, DasDim_name(pDim));
		return NULL;
	}

	/* First check for user overrides via and external variable name map */
	const char* sName = _VarNameMap_getName(pMap, nPktId, pVar);
	if(sName != NULL){
		strncpy(sBuf, sName, uBufLen - 1);
		return sBuf;
	}

	/* No override: Try var cdfName property for this variable specifically */
	const DasProp* pVarName = DasDesc_localProp((const DasDesc*)pVar, "cdfName");
	if( pVarName != NULL){
		strncpy(sBuf, DasProp_value(pVarName), uBufLen - 1);
		return sBuf;	
	}

	DasVar* pPtVar = DasDim_pointVar(pDim);
	DasVar* pRefVar = DasDim_var(pDim, DASDIM_ROLE_REF);

	/* No var cdfName: Try time special case. (Would be nice to ditch this) */
	if( (DasDim_type(pDim) == DASDIMTYPE_COORD)&&(strcmp(DasDim_physDim(pDim), "time") == 0)){
		if((pVar == pPtVar) || (pVar == pRefVar) )
			strncpy(sBuf, "Epoch", uBufLen - 1);
		else if(pVar == DasDim_var(pDim, DASDIM_ROLE_OFFSET))
			strncpy(sBuf, "EpochOffset", uBufLen - 1);

		return sBuf;
	}
	
	/* Not time: See if we can consider ourselves representative of the whole
	   phys-dim group. Use the dim cdfName if present */
	const DasProp* pDimName = DasDesc_localProp((DasDesc*)pDim, "cdfName");

	if( (pVar == pPtVar)||(pVar == pRefVar)){
		if(pDimName)
			strncpy(sBuf, DasProp_value(pDimName), uBufLen - 1);
		else
			strncpy(sBuf, DasDim_name(pDim), uBufLen - 1);
	}
	else{
		
		if(pDimName)
			snprintf(sBuf, uBufLen - 1, "%s_%s", DasProp_value(pDimName), sRole);
		else 
			/* The final fallback, ex: freq_max */
			snprintf(sBuf, uBufLen - 1, "%s_%s", DasDim_name(pDim), sRole);
	}

	return sBuf;
}

/* Make a flattened namespace name for a variable, in NON-Skeleton mode.
 * (Skeleton mode links existing variables by DasVar_cdfName() alone.)
 *
 * Names from a variable map or a cdfName on the variable are exact.  Datasets
 * in a group are always qualified by group and dataset name so that names
 * are stable across packet orders.  Datasets with no group keep short names
 * and add the dataset name only on a collision.
 */
const char* DasVar_cdfUniqName(
	struct context* pCtx, DasDim* pDim, const DasVar* pVar, char* sBuf, size_t uBufLen
){

	CDFid nCdfId = pCtx->nCdfId;

	DasDs* pDs = (DasDs*) DasDesc_parent((DasDesc*)pDim);
	int nPktId = 0;
	if(pCtx->pVarMap != NULL)
		nPktId = DasStream_pktId((DasStream*)DasDesc_parent((DasDesc*)pDs), (DasDesc*)pDs);

	DasVar_cdfName(pDim, pVar, sBuf, uBufLen, pCtx->pVarMap, nPktId);

	/* A name from the variable map or a variable's own cdfName is the
	   writer's choice and is used exactly (Juno's LFRL, LFRH, ...). */
	bool bExact = (_VarNameMap_getName(pCtx->pVarMap, nPktId, pVar) != NULL) ||
	              (DasDesc_localProp((const DasDesc*)pVar, "cdfName") != NULL);

	size_t uSz = DASID_SZ * 2;
	char sBase[DASID_SZ * 2] = {'\0'};
	const char* sGroup = DasDs_group(pDs);
	const char* sDsName = DasDs_name(pDs);

	if(bExact){
		strncpy(sBase, sBuf, uSz - 1);
	}
	else if(sGroup[0] != '\0'){
		/* A group means more datasets with the same variables may follow, so
		   grouped names are always qualified. */
		bool bVar   = (strcmp(sBuf, sGroup) != 0);
		size_t uGrp = strlen(sGroup);
		bool bGroup = !((strncmp(sDsName, sGroup, uGrp) == 0) &&
		                ((sDsName[uGrp] == '_')||(sDsName[uGrp] == '\0')));
		snprintf(sBase, uSz - 1, "%s%s%s%s%s",
			bVar ? sBuf : "", bVar ? "_" : "",
			bGroup ? sGroup : "", bGroup ? "_" : "",
			sDsName
		);
	}
	else{
		/* No group: the short name, as the dataset's writer laid it out (the
		   TRACERS L1B names).  On a collision add the dataset name, which
		   should be unique within the null group. */
		strncpy(sBase, sBuf, uSz - 1);
		if(CDFconfirmzVarExistence(nCdfId, sBase) == CDF_OK)
			snprintf(sBase, uSz - 1, "%s_%s", sBuf, sDsName);
	}

	/* Truncating to the buffer, or two exact names that agree, can still hit
	   a name that's taken, so count up until it isn't */
	int nKeep = (int)strlen(sBase);
	if(nKeep > (int)uBufLen - 1) nKeep = (int)uBufLen - 1;
	snprintf(sBuf, uBufLen, "%.*s", nKeep, sBase);
	for(int n = 1; CDFconfirmzVarExistence(nCdfId, sBuf) == CDF_OK; ++n){
		char sSfx[16];
		int nSfx = snprintf(sSfx, sizeof(sSfx), "_%d", n);
		int nRoom = (int)uBufLen - 1 - nSfx;
		snprintf(sBuf, uBufLen, "%.*s%s", (nKeep < nRoom) ? nKeep : nRoom, sBase, sSfx);
		if(n == 1)
			daslog_warnf("CDF variable name %.*s is taken, using %s", nKeep, sBase, sBuf);
	}
	return sBuf;
}


/* Sequences pour themselves into the shape of the containing dataset
   so the dataset shape is needed here.  Vectors with just a single 
   component have the internal index dropped
*/
long DasVar_cdfNonRecDims(
	int nDsRank, ptrdiff_t* pDsShape, const DasVar* pVar, long* pNonRecDims
){
	ptrdiff_t aShape[DASIDX_MAX];

	DasVar_shape(pVar, aShape);
	long nUsed = 0;
	for(int i = 1; i < nDsRank; ++i){
		if(aShape[i] == DASIDX_RAGGED)
			return -1 * daserrf(PERR, 
				"Ragged indexes in non-record indexes are not supported by CDFs"
			);
		
		if(aShape[i] != DASIDX_UNUSED){
			if(aShape[i] < 1){
				if(pDsShape[i] < 1){
					return -1 * daserrf(
						PERR, "Ragged datasets with sequences are not yet supported"
					);
				}
				pNonRecDims[nUsed] = pDsShape[i];
			}
			else
				pNonRecDims[nUsed] = aShape[i];
			++nUsed;
		}
	}

	/* A composite's internal shape collapses to *one* trailing CDF dimension in
	   C order, however many levels it has: ISTP labels a dimension with one
	   flat list, so a 3;3 matrix is nine labeled cells to a CDF reader.  What the
	   run means does not enter into how much room it takes. */
	long nComps = DasVar_cdfNumComps(pVar);
	if(nComps > 1){
		pNonRecDims[nUsed] = nComps;
		++nUsed;
	}

	return nUsed;
}

/* Text whose items have no fixed width, e.g. utf8 with itemBytes="*" */
static bool _DasVar_cdfIsRaggedText(const DasVar* pVar)
{
	if(DasVar_vt(pVar) != DASVT_TEXT) return false;
	ptrdiff_t aIntr[DASIDX_MAX] = {0};
	DasVar_intrShape(pVar, aIntr);
	return (aIntr[0] < 1);
}

/** create a unique variable in the cdf output file 
 * 
 * @param[out] sNameBuf a buffer to receive the variable name must point to at least
 *        DASID_SZ bytes of space
 */
das_errcode makeCdfVar(
	struct context* pCtx, DasDim* pDim, DasVar* pVar, int nDsRank, ptrdiff_t* pDsShape,
	char* sNameBuf
){
	CDFstatus iStatus = 0;
	ptrdiff_t aMin[DASIDX_MAX] = {0};
	ptrdiff_t aMax[DASIDX_MAX] = {0};

	long aNonRecDims[DASIDX_MAX] = {0};
	/* Sequence variables mold themselves to the shape of the containing dataset so
	   the dataset shape has to be passed in a well */
	long nNonRecDims = DasVar_cdfNonRecDims(nDsRank, pDsShape, pVar, aNonRecDims);
	if(nNonRecDims < 0)
		return PERR;

	/* Create the associated variances array */
	long nRecVary = DasVar_isDegenerate(pVar, 0) ? NOVARY : VARY;
	long aDimVary[DASIDX_MAX - 1] = {NOVARY,NOVARY,NOVARY,NOVARY,NOVARY,NOVARY,NOVARY};
	for(int i = 0; i < nNonRecDims; ++i){
		if(aNonRecDims[i] > 0)
			aDimVary[i] = VARY;
	}

	/* Attach a small var_cdf_info_t struct to the variable to track the 
	   variable ID as well as the last written record index */
	DasVar_addCdfInfo(pVar);

	/* Make a new CDF variable... or get an existing one */

	if(Ctx_hasTplt(pCtx)){
		/* We're using a skeleton, so find the existing variable and link it. */
		DasDs* pDs = (DasDs*) DasDesc_parent((DasDesc*)pDim);
		int nPktId = 0;
		if(pCtx->pVarMap != NULL)
			nPktId = DasStream_pktId((DasStream*)DasDesc_parent((DasDesc*)pDs), (DasDesc*)pDs);

		if(! DasVar_cdfName(pDim, pVar, sNameBuf, DASID_SZ - 1, pCtx->pVarMap, nPktId))
			return PERR;

		/* If the name is '-' then just set this variable to be dropped from the output */
		/*
		if(sNameBuf[0] == '-'){
			DasVar_cdfId(pVar) = DROP_VAR_ID;
			daslog_infof("Variable %s:%s from packet %d dropped by user request.",
				DasDim_name(pDim), DasVar_role(pVar), nPktId
			);
			return DAS_OKAY;
		}
		*/

		long nVarNum = CDFgetVarNum(pCtx->nCdfId, sNameBuf);
		if(nVarNum >= 0){
			DasVar_cdfId(pVar) = nVarNum;
			if(DasVar_vt(pVar) == DASVT_TEXT){
				long nElems = 0;
				if(CDF_MAD(CDFgetzVarNumElements(pCtx->nCdfId, nVarNum, &nElems)))
					return PERR;
				DasVar_cdfPadLen(pVar) = nElems;
			}
		}
		else{
			_cdfOkayish(nVarNum);
			return PERR;
		}
	}
	else{
		/* No skeletons, make a new unique variable */
		if(DasVar_cdfUniqName(pCtx, pDim, pVar, sNameBuf, DASID_SZ - 1) == NULL)
			return PERR;

		/* If this var is to be interpreted as a text value, we'll need strlen */
		long nCharLen = 1L;
		long nCdfType = DasVar_cdfType(pVar);
		if((nCdfType == CDF_CHAR)||(nCdfType == CDF_UCHAR)){
			ptrdiff_t aIntr[DASIDX_MAX] = {0};
			DasVar_intrShape(pVar, aIntr);
			nCharLen = aIntr[0];

			/* CDF strings are fixed width, and the records have not arrived
			   yet, so the stream has to say how wide */
			if(_DasVar_cdfIsRaggedText(pVar)){
				const DasProp* pLen = DasDesc_localProp((DasDesc*)pDim, "cdfCharLen");
				int64_t nLen = 0;
				if((pLen == NULL)||(DasProp_toInts(pLen, &nLen, 1) != 1)||(nLen < 1))
					return daserrf(PERR,
						"Variable %s holds variable length text, which needs an "
						"integer cdfCharLen property on its <%s> element to set "
						"the CDF string width", sNameBuf,
						(DasDim_type(pDim) == DASDIMTYPE_COORD) ? "coord" : "data"
					);
				nCharLen = (long)nLen;
			}
			/* Fixed width text goes through the same per-record copy: the array
			   keeps a terminator after each item, so its rows are not CDF
			   string slots */
			DasVar_cdfPadLen(pVar) = nCharLen;
		}

		daslog_infof("Auto variable %s", sNameBuf);

		iStatus = CDFcreatezVar(
			pCtx->nCdfId,                      /* CDF File ID */
			sNameBuf,                          /* Variable's name */
			DasVar_cdfType(pVar),              /* CDF Data type of variable */
			nCharLen,                          /* Character length, if needed */
			nNonRecDims,                       /* collapsed rank after index 0 */
			aNonRecDims,                       /* collapsed size in each index, after 0 */
			nRecVary,                          /* True if varies in index 0 */
			aDimVary,                          /* Array of varies for index > 0 */
			DasVar_cdfIdPtr(pVar)              /* The ID of the variable created */
		);
		if(!_cdfOkayish(iStatus))
			return PERR;
	}

	/* For TT2000 fill values are hard coded, and almost never used */
	if(pCtx->bIstp && (DasVar_cdfType(pVar) == CDF_TIME_TT2000)){
		if(writeVarAttr(pCtx, DasVar_cdfId(pVar), "FILLVAL", CDF_TIME_TT2000, g_tt2kfill))
			return PERR;
	}

	/* If the data types is not TT2000 and doesn't start with 'Epoch' and
	   is empty, go ahead and compress it if we're able */
	long nRecs = 0;
	CDFgetzVarNumRecsWritten(pCtx->nCdfId, DasVar_cdfId(pVar), &nRecs);

	if( (pCtx->bCompress) && (DasVar_cdfType(pVar) != CDF_TIME_TT2000)
		&& ( strncasecmp(sNameBuf, "epoch", 5) != 0)
		&& (nRecs < 1)
	){
		long cType = GZIP_COMPRESSION;
		long cParams[CDF_MAX_PARMS];
		cParams[0] = 6L;
		if(CDF_MAD(CDFsetzVarCompression(
			pCtx->nCdfId, DasVar_cdfId(pVar), cType, cParams
		)))
			return PERR;
	}

	if(nRecVary == VARY)
		return DAS_OKAY;  /* Done with rec-varying variables */


	/* Looks like it's not record varying, go ahead and write it now */
	
	/* We have a bit of a problem here.  DasVar works hard to make sure
	   you never have to care about the internal data storage and degenerate
	   indices, but ISTP CDF *wants* to know this information (back in the
	   old days of rVariables this worked, grrr).  So what we have to do 
	   is ask for a subset that ONLY contains non-degenerate information.

	   To be ISTP compliant, use the variable's index map and "punch out"
	   overall dataset indexes that don't apply. */

	aMax[0] = 1;  /* We don't care about the 0-th index, we're not record varying */

	for(int r = 1; r < nDsRank; ++r){
		if(pDsShape[r] > 0){
			if(DasVar_isDegenerate(pVar, r))
				aMax[r] = 1;
			else{
				if(pDsShape[r] == DASIDX_RAGGED)
					return daserrf(PERR, "CDF does not allow ragged array lengths "
						"after the zeroth index.  We could get around using by loading "
						"all data in RAM and using fill values when writing the CDF "
						"but have chosen not to do so at this time."
					);
				else
					aMax[r] = pDsShape[r];
			}
		}
		else
			aMax[r] = 1;
	}

	/* Force all sequences and binary variables to take on concrete values, and
	   square off anything ragged: a CDF record is a rectangle, so the Qube
	   call is the one that matches the destination. */
	DasAry* pAry = new_DasAry_subsetQube(pVar, nDsRank, aMin, aMax, NULL);
	if(pAry == NULL)
		return PERR;   /* the subset call logged why */

	ptrdiff_t aAryShape[DASIDX_MAX] = DASIDX_INIT_UNUSED;
	ptrdiff_t aTmp[DASIDX_MAX] = DASIDX_INIT_UNUSED;
	int nAryRank = DasAry_shape(pAry, aAryShape);

	ptrdiff_t nLen = 0;
	das_vt vt = DasAry_vt(pAry);
	const uint8_t* pVals = DasAry_valsIn(pAry, vt, DAS_ADDR0, &nLen);
	if(nLen < 0){
		dec_DasAry(pAry);
		return PERR;
	}

	/* Put index information into data types needed for function call */
	static const long indices[DASIDX_MAX]  = {0,0,0,0, 0,0,0,0};
	long counts[DASIDX_MAX]                 = {0,0,0,0, 0,0,0,0};
	static const long intervals[DASIDX_MAX] = {1,1,1,1, 1,1,1,1};

	/* shave off any length 1 indexes after the first when saving to CDF */
	int iDimOut = 0;
	for(int iDimIn = 0; iDimIn < nAryRank; ++iDimIn){
		if((iDimIn > 0) && (aAryShape[iDimIn] == 1)) continue;
		counts[iDimOut] = aAryShape[iDimIn];
		++iDimOut;
	}

	iStatus = CDFhyperPutzVarData(
		pCtx->nCdfId, /* CDF File ID */
		DasVar_cdfId(pVar),  /* Shamelessly use point as an long int storage */
		0, /* record start */
		1, /* number for records to write */
		1, /* record interval */
		indices, /* Dimensional index start positions */
		counts,   /* Number of intervals along each array dimension */
		intervals, /* Writing intervals along each array dimension */
		pVals
	);

	dec_DasAry(pAry);

	if(!_cdfOkayish(iStatus))
		return PERR;
	
	return DAS_OKAY;
}

/* ************************************************************************* */
/* Writing Label Properties */

/* The CDF dimension a composite's components occupy, numbered the ISTP way:
   1 is the first non-record dimension.  Components are always last. */
static int _cdfCompDimIdx(const DasVar* pVar)
{
	ptrdiff_t aShape[DASIDX_MAX] = DASIDX_INIT_UNUSED;
	int nRank = DasVar_shape(pVar, aShape);
	int iDim = 1;
	for(int i = 1; i < nRank; ++i)
		if(aShape[i] != DASIDX_UNUSED) ++iDim;
	return iDim;
}

/* Write one NRV character variable holding a string per component and point
   an attribute at it.  LABL_PTR_n and UNIT_PTR_n are the same shape of thing:
   n is the component dimension and the pointee has one entry per component,
   space padded to a common length the way every ISTP label variable is. */
static das_errcode _writeCompPtr(
	struct context* pCtx, DasVar* pVar, const char* sSuffix, const char* sWhat,
	const char* sAttr, char** psVals, int nComp
){
	CDFstatus iStatus; /* Used by CDF_MAD macro */

	int nMaxLen = 1;
	for(int i = 0; i < nComp; ++i){
		int nLen = strlen(psVals[i]);
		if(nLen > nMaxLen) nMaxLen = nLen;
	}

	char sVarName[CDF_VAR_NAME_LEN256] = {'\0'};
	if(CDF_MAD(CDFgetzVarName(pCtx->nCdfId, DasVar_cdfId(pVar), sVarName)))
		return PERR;

	char sPtrVarName[CDF_VAR_NAME_LEN256] = {'\0'};
	snprintf(sPtrVarName, CDF_VAR_NAME_LEN256 - 1, "%s_%s", sVarName, sSuffix);

	long nPtrVarId = 0;
	long nDimVary = VARY;
	long nNumComp = nComp;
	if(CDF_MAD(CDFcreatezVar(
		pCtx->nCdfId, sPtrVarName, CDF_CHAR, nMaxLen, 1, &nNumComp, NOVARY,
		&nDimVary, &nPtrVarId
	)))
		return PERR;

	long nDimIndices = 0;
	if(CDF_MAD(CDFsetzVarSeqPos(pCtx->nCdfId, nPtrVarId, 0, &nDimIndices)))
		return PERR;

	char* sPad = (char*)malloc(nMaxLen + 1);
	for(int i = 0; i < nComp; ++i){
		memset(sPad, ' ', nMaxLen);
		sPad[nMaxLen] = '\0';
		memcpy(sPad, psVals[i], strlen(psVals[i]));
		if(CDF_MAD(CDFputzVarSeqData(pCtx->nCdfId, nPtrVarId, sPad))){
			free(sPad);
			return PERR;
		}
	}
	free(sPad);

	if(writeVarStrAttr(pCtx, nPtrVarId, "VAR_TYPE", "metadata") != DAS_OKAY)
		return PERR;

	char sBuf[256] = {'\0'};
	snprintf(sBuf, 255, "%s component %s", sVarName, sWhat);
	if(writeVarStrAttr(pCtx, nPtrVarId, "FIELDNAM", sBuf) != DAS_OKAY)
		return PERR;
	if(pCtx->bIstp){
		if(writeVarStrAttr(pCtx, nPtrVarId, "CATDESC", sBuf) != DAS_OKAY)
			return PERR;
		if(writeVarStrAttr(pCtx, nPtrVarId, "FORMAT", "%s") != DAS_OKAY)
			return PERR;
	}

	snprintf(sBuf, 32, "%s_%d", sAttr, _cdfCompDimIdx(pVar));
	return writeVarStrAttr(pCtx, DasVar_cdfId(pVar), sBuf, sPtrVarName);
}

/* "0;1;2" and friends: the storage order every system defaults to */
static bool _isAscendingOrder(const char* sOrder)
{
	int nLast = -1;
	for(const char* p = sOrder; *p != '\0'; ++p){
		if(*p == ';') continue;
		if((*p < '0')||(*p > '9')) return false;
		if(*p - '0' != nLast + 1) return false;
		++nLast;
	}
	return true;
}

/* "sysorder" -> "opsSysorder": das attribute names are camel case after the
   Java roots of das2, and a lower case first letter can never collide with
   an ISTP name. */
static void _opsAttrName(const char* sParam, char* sBuf, size_t uLen)
{
	snprintf(sBuf, uLen - 1, "ops%s", sParam);
	if(sBuf[3] != '\0') sBuf[3] = toupper(sBuf[3]);
}

/* COMPONENT_SYSTEM and COMPONENT_ORDER for a vector or position.  Both are
   written even for the defaults (cartesian, ascending): a non-das reader has
   no other way to know that a lone "theta" table is one component of a
   direction and not a free-standing angle.  See notes/das_cdf_extensions.md */
static das_errcode _addCompSysAttrs(struct context* pCtx, DasVar* pVar)
{
	const DasForm* pForm = DasVar_form(pVar);
	long iVar = DasVar_cdfId(pVar);

	uint8_t uSys = DASVECSYS_UNKNOWN;
	const uint8_t* pDirs = NULL;
	if(DasForm_isKind(pForm, DASFORM_VEC)){
		uSys  = DasFormVec_sysId(pForm);
		pDirs = DasFormVec_dirs(pForm);
	}
	else if(DasForm_isKind(pForm, DASFORM_POS)){
		uSys  = DasFormPos_sysId(pForm);
		pDirs = DasFormPos_dirs(pForm);
	}
	else
		return DAS_OKAY;

	const char* sSys = dasvecsys_name(uSys);
	if(sSys == NULL) return DAS_OKAY;
	das_errcode nRet = writeVarStrAttr(pCtx, iVar, "COMPONENT_SYSTEM", sSys);
	if(nRet != DAS_OKAY) return nRet;

	long nComp = DasVar_cdfNumComps(pVar);
	if((nComp < 1)||(nComp > 3)) return DAS_OKAY;

	char sOrder[32] = {'\0'};
	for(long i = 0; i < nComp; ++i){
		const char* sName = dasvecsys_dirName(uSys, (pDirs != NULL) ? pDirs[i] : (int)i);
		if(sName == NULL) return DAS_OKAY;
		if(i > 0) strcat(sOrder, ";");
		strcat(sOrder, sName);
	}
	return writeVarStrAttr(pCtx, iVar, "COMPONENT_ORDER", sOrder);
}

/* The <ops> element as attributes, stage one: opsKind plus the parameters.
   A parameter with an ISTP or das-extension name is written under that name
   (here or by _addFrameAttrs) and NOT again as ops<Param>; the rest are
   ops<Param>, values as they arrived.  Defaults a writer would leave off the
   wire are left off here too. */
static das_errcode _addFormAttrs(struct context* pCtx, DasVar* pVar)
{
	const DasForm* pForm = DasVar_form(pVar);
	if(pForm == NULL) return DAS_OKAY;
	long iVar = DasVar_cdfId(pVar);

	bool bExt = DasForm_isKind(pForm, DASFORM_EXT);
	das_errcode nRet = writeVarStrAttr(pCtx, iVar, "opsKind", DasForm_kind(pForm));
	if(nRet != DAS_OKAY) return nRet;

	bool bGeom = DasForm_isKind(pForm, DASFORM_VEC)||DasForm_isKind(pForm, DASFORM_POS);
	if(bGeom && ((nRet = _addCompSysAttrs(pCtx, pVar)) != DAS_OKAY))
		return nRet;

	char sAttr[64] = {'\0'};
	DasFormParamBuf buf;
	const DasProp* pParam = NULL;
	for(int i = 0; (pParam = DasForm_paramAt(pForm, i, &buf)) != NULL; ++i){
		const char* sParam = DasProp_name(pParam);
		const char* sVal = DasProp_value(pParam);

		/* A generic form's parameters belong to a kind das2C does not know, so
		   none of the renaming below applies; they go out as they arrived. */
		if(!bExt){
			/* paramAt reports fixed=false, but so does a stream that never
			   said anything, so writing it would claim more than was known. */
			if((strcmp(sParam, "fixed") == 0)&&(strcmp(sVal, "false") == 0)) continue;

			/* Named elsewhere, by _addFrameAttrs: frame -> FRAME_NAME, fixed ->
			   FRAME_FIXED, and a position's body -> FRAME_ORIGIN.  System and
			   sysorder -> COMPONENT_* above. */
			if(bGeom && (strcmp(sParam, "frame") == 0)) continue;
			if(bGeom && (strcmp(sParam, "fixed") == 0)) continue;
			if(bGeom && (strcmp(sParam, "body") == 0)) continue;
			if(bGeom && (strcmp(sParam, "sysorder") == 0)) continue;
			if(bGeom && (strcmp(sParam, "system") == 0)) continue;
			if(strcmp(sParam, "system") == 0){
				if((nRet = writeVarStrAttr(pCtx, iVar, "COMPONENT_SYSTEM", sVal)) != DAS_OKAY) return nRet;
				continue;
			}

			if((strcmp(sParam, "sysorder") == 0)&&_isAscendingOrder(sVal)) continue;
		}
		_opsAttrName(sParam, sAttr, 64);
		if((nRet = writeVarStrAttr(pCtx, iVar, sAttr, sVal)) != DAS_OKAY) return nRet;
	}
	return DAS_OKAY;
}

/* Stage two: the frame and tensor attributes, by the names in
   notes/das_cdf_extensions.md.  ISTP proposal names where they mean what
   das means (FRAME_ORIGIN, TENSOR_ORDER, REPRESENTATION_N), das extension names
   otherwise.  The frame goes in FRAME_NAME, not the proposal's
   COORDINATE_SYSTEM, which reads too much like COMPONENT_SYSTEM; a consumer
   that wants the proposal spelling gets it from -p FRAME_NAME:COORDINATE_SYSTEM,
   just as a mission alias such as COORD_FRAME is --prop-map's job. */
static das_errcode _addFrameAttrs(struct context* pCtx, DasVar* pVar)
{
	const DasForm* pForm = DasVar_form(pVar);
	if(pForm == NULL) return DAS_OKAY;
	long iVar = DasVar_cdfId(pVar);
	das_errcode nRet = DAS_OKAY;
	int32_t nOrder = 0;

	if(DasForm_isKind(pForm, DASFORM_ROT)){
		const char* sSys = DasForm_param(pForm, "system", NULL);
		if((sSys != NULL)&&(strcmp(sSys, "matrix") == 0)){
			nOrder = 2;
			return writeVarAttr(pCtx, iVar, "TENSOR_ORDER", CDF_INT4, (const uint8_t*)&nOrder);
		}
		return DAS_OKAY;
	}

	bool bPos = DasForm_isKind(pForm, DASFORM_POS);
	if(!bPos && !DasForm_isKind(pForm, DASFORM_VEC)) return DAS_OKAY;

	const char* sFrame = DasForm_param(pForm, "frame", NULL);
	if((sFrame != NULL)&&((nRet = writeVarStrAttr(pCtx, iVar, "FRAME_NAME", sFrame)) != DAS_OKAY))
		return nRet;

	/* A position's body is its origin, which the proposal already names.
	   Fixed is written only when true: false is also what a stream that never
	   said anything carries, so writing it would claim more than was known. */
	if(bPos){
		nRet = writeVarStrAttr(pCtx, iVar, "FRAME_ORIGIN", DasFormPos_body(pForm));
		if(nRet != DAS_OKAY) return nRet;
		if(DasFormPos_isFixed(pForm) &&
		   ((nRet = writeVarStrAttr(pCtx, iVar, "FRAME_FIXED", "true")) != DAS_OKAY))
			return nRet;
	}
	/* TENSOR_ORDER promises a component dimension; a one-component variable
	   has none, its last CDF dimension is a real index */
	nOrder = 1;
	if((DasVar_cdfNumComps(pVar) > 1) &&
	   ((nRet = writeVarAttr(pCtx, iVar, "TENSOR_ORDER", CDF_INT4, (const uint8_t*)&nOrder)) != DAS_OKAY))
		return nRet;


	/* the component symbols in storage order, one per cell */
	long nComp = DasVar_cdfNumComps(pVar);
	if(nComp < 2) return DAS_OKAY;
	char** psSym = (char**)calloc(nComp, sizeof(char*));
	char* pStore = (char*)calloc(nComp, DASCDF_COMP_STR_SZ);
	bool bAll = true;
	for(long i = 0; i < nComp; ++i){
		psSym[i] = pStore + i*DASCDF_COMP_STR_SZ;
		const char* sSym = DasVar_compSym(pVar, (int)i);
		if(sSym == NULL){ bAll = false; break; }
		strncpy(psSym[i], sSym, DASCDF_COMP_STR_SZ - 1);
	}
	if(bAll)
		nRet = _writeCompPtr(pCtx, pVar, "rep", "representation", "REPRESENTATION", psSym, (int)nComp);
	free(pStore);
	free(psSym);
	return nRet;
}

das_errcode makeCompLabels(struct context* pCtx, DasDim* pDim, DasVar* pVar)
{
	/* compLabel has been retired, warn for now. */
	static bool bWarnedCompLbl = false;
	if(!bWarnedCompLbl && (DasDesc_localProp((DasDesc*)pDim, "compLabel") != NULL)){
		daslog_warn(
			"This stream sets compLabel, which das3_cdf no longer reads.  Put "
			"one label per component in a stringArray 'label' property on the "
			"variable instead."
		);
		bWarnedCompLbl = true;
	}

	/* Sized by the variable, since a 3;3;3 tensor is as legal as a pair */
	long nComp = DasVar_cdfNumComps(pVar);
	char** psBuf = (char**)calloc(nComp, sizeof(char*));
	char* pStore = (char*)calloc(nComp, DASCDF_COMP_STR_SZ);
	for(long i = 0; i < nComp; ++i) psBuf[i] = pStore + i*DASCDF_COMP_STR_SZ;

	das_errcode nRet = DAS_OKAY;
	int nGot = DasVar_compLbls(pVar, psBuf, nComp, DASCDF_COMP_STR_SZ - 1);
	if(nGot < 0)
		nRet = -1 * nGot;
	else if(nGot == 1)
		nRet = writeVarStrAttr(pCtx, DasVar_cdfId(pVar), "LABEL", psBuf[0]);
	else
		nRet = _writeCompPtr(pCtx, pVar, "comp_lbl", "labels", "LABL_PTR", psBuf, nGot);

	free(pStore);
	free(psBuf);
	return nRet;
}

/* Per-component units, where needed based on the formalism. For all das2C 
   formalisms, angles are always degrees, so a polar pair or a curvilinear
   system carries the variable's units on its lengths, but always degrees on
   its angles.

   Fills psBuf in storage order and returns the number of componets, or 0 when
   all components share the same units. */
static int _cdfCompUnits(
	const DasVar* pVar, const char* sUnits, char** psBuf, int nMax, size_t uLenEa
){
	const DasForm* pForm = DasVar_form(pVar);
	if(pForm == NULL) return 0;

	int nComp = (int)DasVar_cdfNumComps(pVar);
	if((nComp < 2)||(nComp > nMax)) return 0;

	if(DasForm_isKind(pForm, DASFORM_CPLX)){
		if(DasFormCplx_sysId(pForm) != DASCPLXSYS_POLAR) return 0;
		strncpy(psBuf[0], sUnits, uLenEa - 1);
		strncpy(psBuf[1], DASUNITS_DEGREES, uLenEa - 1);
		return 2;
	}

	const uint8_t* pDirs = NULL;
	uint8_t uSys = DASVECSYS_UNKNOWN;
	if(DasForm_isKind(pForm, DASFORM_VEC)){
		uSys  = DasFormVec_sysId(pForm);
		pDirs = DasFormVec_dirs(pForm);
	}
	else if(DasForm_isKind(pForm, DASFORM_POS)){
		uSys  = DasFormPos_sysId(pForm);
		pDirs = DasFormPos_dirs(pForm);
	}
	else
		return 0;

	/* which canonical components are angles, per system */
	bool aAngle[3] = {false, false, false};
	switch(uSys){
	case DASVECSYS_CYL:     aAngle[1] = true; break;
	case DASVECSYS_SPH:
	case DASVECSYS_CENTRIC: aAngle[1] = true; aAngle[2] = true; break;
	case DASVECSYS_DETIC:
	case DASVECSYS_GRAPHIC: aAngle[0] = true; aAngle[1] = true; break;
	default: return 0;   /* cartesian: one units covers every component */
	}
	if(nComp > 3) return 0;

	for(int i = 0; i < nComp; ++i){
		uint8_t uDir = (pDirs != NULL) ? pDirs[i] : (uint8_t)i;
		strncpy(psBuf[i], aAngle[uDir] ? DASUNITS_DEGREES : sUnits, uLenEa - 1);
	}
	return nComp;
}

/* ************************************************************************ */

das_errcode writeVarProps(
	struct context* pCtx, DasDim* pDim, DasVar* pVar, VarInfo* pCoords, size_t uCoords
){
	char sAttrName[64] = {'\0'};

	/* Find and set my dependencies.  The rules:
	 *
	 *   1) Start at the variable's highest used index.
	 *   2) If the variable provides a dependency, it can't have that dependency
	 */

	/* Find out if I happen to also be a coordinate */
	int iAmDep = -1;
	if(DasDim_type(pDim) == DASDIMTYPE_COORD){
		for(size_t u = 0; u < uCoords; ++u){
			if((pCoords + u)->pVar == pVar){
				iAmDep = (pCoords + u)->iDep;
				break;
			}
		}
	}

	ptrdiff_t aVarShape[DASIDX_MAX];
	DasVar_shape(pVar, aVarShape);
	int iIdxMax = _maxIndex(aVarShape);

	/* There could be holes in the indexes used by the dataset, so 
	   collapse the deps numbers */
	int iDep = -1;
	for(int i = 0; i <= iIdxMax; ++i)
		if((aVarShape[i] > -1)&&(i != iAmDep)) ++iDep;

	for(int iIdx = iIdxMax; iIdx >= 0; --iIdx){

		/* Either not record varying, or not affected by this index */
		if(DasVar_isDegenerate(pVar, 0)||DasVar_isDegenerate(pVar, iIdx))
			continue;

		if(iIdx == iAmDep)
			continue;

		/* Find the dependency for my current index */
		int nDepNum = iDep;
		for(size_t u = 0; u < uCoords; ++u){
			if((pCoords + u)->iDep == iIdx){
				snprintf(sAttrName, 15, "DEPEND_%d", iDep);
				--iDep;
				writeVarStrAttr(
					pCtx,
					DasVar_cdfId(pVar),
					sAttrName,
					(pCoords+u)->sCdfName /* CDF name of the coordinate */
				);
			}
		}

		/* A coordinate along this index that lost the DEPEND to another,
		   typically per-step time offsets beside an energy table.  Index 0
		   is skipped: a record varying coordinate already points at time
		   through its own DEPEND_0. */
		if((iIdx == 0)||(nDepNum == iDep)) continue;
		const char* sAux = NULL;
		for(size_t u = 0; u < uCoords; ++u){
			const VarInfo* pVi = pCoords + u;
			if((pVi->iDep != -1)||(pVi->iMaxIdx != iIdx)||(pVi->sCdfName[0] == '\0'))
				continue;
			if(sAux == NULL){
				sAux = pVi->sCdfName;
				snprintf(sAttrName, 20, "AUX_DEPEND_%d", nDepNum);
				writeVarStrAttr(pCtx, DasVar_cdfId(pVar), sAttrName, sAux);
			}
			else{
				daslog_warnf("%s: %s also runs along index %d, but only %s fits in "
					"AUX_DEPEND_%d", DasDim_name(pDim), pVi->sCdfName, iIdx, sAux, nDepNum);
			}
		}
	}

	/* Intercept DASVT_TIME structure variables and save the units at ns */
	char sConvert[128] = {'\0'};
	const char* sUnits = " ";
	if(DasVar_vt(pVar) == DASVT_TIME)
		sUnits = "ns";
	else if (DasVar_units(pVar) != NULL){
		if(DasUnits_isTimePoint(DasVar_units(pVar)))
			sUnits = DasUnits_toInterval(DasVar_units(pVar));
		else{
			sUnits = DasVar_units(pVar);
			/* Convert all instances of ** to ^ follow the CDF convention */
			bool bLastStar = false;
			char* pWrite = sConvert;
			for(int i = 0; (i < strlen(sUnits))&&(i < 127); ++i){
				if(sUnits[i] == '*'){
					if(bLastStar){
						*pWrite = '^'; ++pWrite;
						bLastStar = false;
					}
					else{
						bLastStar = true;
					}
				}
				else{
					if(bLastStar){ *pWrite = '*'; ++pWrite; bLastStar = false; }
					*pWrite = sUnits[i]; ++pWrite;
				}
			}
			sUnits = sConvert;
		}
	}

	/* One UNITS unless the formalism requires more then one; then UNIT_PTR
	   names each component's units instead. ISTP expects only one attribute
	   or the other. */
	char aUnitStore[3][DASCDF_COMP_STR_SZ] = {{'\0'}};
	char* psUnits[3] = { aUnitStore[0], aUnitStore[1], aUnitStore[2] };
	int nUnitComps = _cdfCompUnits(pVar, sUnits, psUnits, 3, DASCDF_COMP_STR_SZ);
	if(nUnitComps > 0){
		das_errcode nUnitRet = _writeCompPtr(
			pCtx, pVar, "comp_units", "units", "UNIT_PTR", psUnits, nUnitComps
		);
		if(nUnitRet != DAS_OKAY) return nUnitRet;
	}
	else
		writeVarStrAttr(pCtx, DasVar_cdfId(pVar), "UNITS", sUnits);

	/* VAR_TYPE: coordinates are support by construction; a data dimension
	   may say varType=support (a common das property, descriptive only) */
	const char* sVarType = "data";
	const char* sWant = DasDesc_val((DasDesc*)pDim, "varType");
	if(DasDim_type(pDim) == DASDIMTYPE_COORD){
		sVarType = "support_data";
		if(sWant != NULL)
			daslog_warnf("varType=%s on coordinate %s ignored, coordinates are support_data",
				sWant, DasDim_name(pDim));
	}
	else if(sWant != NULL){
		if(strcmp(sWant, "support") == 0)      sVarType = "support_data";
		else if(strcmp(sWant, "data") == 0)    sVarType = "data";
		else
			daslog_warnf("varType=%s on %s is not 'data' or 'support', writing VAR_TYPE=data",
				sWant, DasDim_name(pDim));
	}
	writeVarStrAttr(pCtx, DasVar_cdfId(pVar), "VAR_TYPE", sVarType);

	/* Component labels for every composite, and the frame for those that have one */
	das_errcode nRet;
	if(DasVar_cdfHasComps(pVar)){
		if( (nRet = makeCompLabels(pCtx, pDim, pVar)) != DAS_OKAY)
			return nRet;
	}

	/* The formalism rides on the variable, not the dimension, since a
	   dimension can carry a reference vector in one frame and an offset in
	   another.  A one-component composite gets it too when it is geometric:
	   without COMPONENT_* and the frame, one component of a direction is
	   indistinguishable from a free-standing angle.  A lone linear or
	   complex component carries nothing worth writing. */
	const DasForm* pForm = DasVar_form(pVar);
	bool bGeom1 = (DasVar_vt(pVar) == DASVT_COMP) && (pForm != NULL) &&
		(DasForm_isKind(pForm, DASFORM_VEC)||DasForm_isKind(pForm, DASFORM_POS));
	if(DasVar_cdfHasComps(pVar) || bGeom1){
		if( (nRet = _addFormAttrs(pCtx, pVar)) != DAS_OKAY)
			return nRet;
		if( (nRet = _addFrameAttrs(pCtx, pVar)) != DAS_OKAY)
			return nRet;
	}

	/* The ops frame is the authoritative statement, a random "frame" property
	   from the producer must not overwrite the FRAME_NAME written above */
	bool bOpsFrame = (DasVar_cdfHasComps(pVar) || bGeom1) && (pForm != NULL) &&
		(DasForm_isKind(pForm, DASFORM_VEC)||DasForm_isKind(pForm, DASFORM_POS)) &&
		(DasForm_param(pForm, "frame", NULL) != NULL);

	/* Copy down PhyDim properties to variables since CDF has no concept
	   of a Physical Dimension variable group.

	   1. If I'm a point variable assign all properties to me.
	   2. If I am a reference variable, assign most properties to me.
	   3. Resolution goes to the offset variable, if any.
	*/
	/* A set with no parent dimension has no role, which is legal, so this
	   cannot go straight into strcmp. */
	const char* sRole = DasVar_role(pVar);
	bool bIsRef = (sRole != NULL) && (strcmp(sRole, DASDIM_ROLE_REF) == 0);
	if((DasDim_pointVar(pDim) == pVar)||bIsRef){

		size_t uProps = DasDesc_numProps((DasDesc*)pDim);
		for(size_t u = 0; u < uProps; ++u){
			const DasProp* pProp = DasDesc_propAt((DasDesc*)pDim, u);
			if(pProp == NULL) continue;

			if(_isCdfControl(DasProp_name(pProp)))
				continue;
			if(bOpsFrame && (strcmp(DasProp_name(pProp), "frame") == 0))
				continue;

			if(bIsRef && (strcmp(DasProp_name(pProp), "RESOLUTION") == 0))
				continue;

			if(writeVarProp(pCtx, DasVar_cdfId(pVar), pProp) != DAS_OKAY)
				return PERR;
		}
	}
	else{
		if(DasDim_var(pDim, DASDIM_ROLE_OFFSET) == pVar){
			const DasProp* pProp = DasDesc_localProp((DasDesc*)pDim, "RESOLUTION");
			if(pProp != NULL){
				if(writeVarProp(pCtx, DasVar_cdfId(pVar), pProp) != DAS_OKAY)
					return PERR;
			}

			/* Include a handy reference back to my "reference". Easy to do for
			   coords, not so easy for data */
			if(DasDim_type(pDim) == DASDIMTYPE_COORD){
				VarInfo* pRef = VarInfoAry_getByRole(pCoords, uCoords, pDim, DASDIM_ROLE_REF);
				if((pRef != NULL)&&(pRef->sCdfName[0] != '\0')){
					writeVarStrAttr(pCtx, DasVar_cdfId(pVar), "OFFSET_OF", pRef->sCdfName);
				}
			}
		}	
	}

	/* If this is an array var, get the fill value and make a property for it 
	   but only if we're NOT a coordinate! */
	DasAry* pAry = DasVar_ary(pVar);
	if((DasDim_type(pDim) == DASDIMTYPE_DATA) && (pAry != NULL)){
		/* A text array's fill is one byte, not a string; ISTP's string fill
		   is a single blank */
		if(DasVar_vt(pVar) == DASVT_TEXT)
			nRet = writeVarStrAttr(pCtx, DasVar_cdfId(pVar), "FILLVAL", " ");
		else
			nRet = writeVarAttr(pCtx, DasVar_cdfId(pVar), "FILLVAL", DasVar_cdfType(pVar),
			                    DasAry_fill(pAry));
		if(nRet != DAS_OKAY)
			return nRet;
	}

	/* Finally, if there are properties associated with this specific variable,
	   add them as direct variable attributes. */
	size_t uProps2 = DasDesc_numProps((DasDesc*)pVar);
	if(uProps2 > 0){
		for(size_t u = 0; u < uProps2; ++u){
			const DasProp* pProp = DasDesc_propAt((DasDesc*)pVar, u);
			if(pProp == NULL) continue;

			if(_isCdfControl(DasProp_name(pProp)))
				continue;
			if(bOpsFrame && (strcmp(DasProp_name(pProp), "frame") == 0))
				continue;

			if(writeVarProp(pCtx, DasVar_cdfId(pVar), pProp) != DAS_OKAY)
				return PERR;
		}
	}

	return DAS_OKAY;
}

/* ************************************************************************* */
/* This is the key function of the program:

   Property Handling:

      Dataset Props -> Global Area

			Dim Props -> Go to Variable area and are replicated for each variable
			             In addition a suffix is added to indicate the type

			             If a skeleton is supplied that has the relevant property
			             already defined, it is not changed.

			The following auto generated by the structure of the dataset items:

			   DasVar.units ->  CDFvar UNITS
			   Index Map inspection -> Triggers DEPEND_0, _1, etc.

			For the center items, if widths etc. are divided by two and stored
			as:
			    DELTA_PLUS_VAR & DELTA_MINUS_VAR

*/

das_errcode onDataSet(DasDs* pDs, int nPktId, void* pUser)
{
	struct context* pCtx = (struct context*)pUser;


	ptrdiff_t aDsShape[DASIDX_MAX] = DASIDX_INIT_UNUSED;
	int nDsRank = DasDs_shape(pDs, aDsShape);

	daslog_infof("Creating variables for dataset %s,%s", DasDs_group(pDs), DasDs_name(pDs));

	if(daslog_level() <= DASLOG_DEBUG){
		/* Housekeeping datasets can run to tens of KB, size it */
		int nNeed = DasDs_info(pDs, NULL, 0);
		char* sBuf = (char*)malloc(nNeed + 1);
		DasDs_info(pDs, sBuf, nNeed + 1);
		daslog_debugf("%s", sBuf);
		free(sBuf);
	}

	/* Send Data set properties to the global attribute space */
	size_t uProps = DasDesc_numProps((DasDesc*)pDs);
	for(size_t u = 0; u < uProps; ++u){
		const DasProp* pProp = DasDesc_propAt((DasDesc*)pDs, u);
		if(pProp == NULL) continue;

		if(_isCdfControl(DasProp_name(pProp)))
			continue;

		if(writeGlobalProp(pCtx, pProp) != DAS_OKAY)
			return PERR;
	}

	/* Gather all coordinates and determine dependencies */
	size_t u, uCoords = 0;
	VarInfo* pCdfCoords = solveDepends(pDs, &uCoords);  /* <-- Heavy lifter */
	if(pCdfCoords == NULL)
		return PERR;
	
	/* Create variables for each of the dependencies */
	int nRet = DAS_OKAY;
	for(u = 0; u < uCoords; ++u){
		VarInfo* pVi = (pCdfCoords + u);

		if((nRet = makeCdfVar(
			pCtx, pVi->pDim, pVi->pVar, nDsRank, aDsShape, pVi->sCdfName
		)) != DAS_OKAY)
			return nRet;

		nRet = writeVarProps(pCtx, pVi->pDim, pVi->pVar, pCdfCoords, uCoords);
		if(nRet != DAS_OKAY)
			return nRet;
	}

	/* Now for the data variables... */
	size_t uDims = DasDs_numDims(pDs, DASDIMTYPE_DATA);
	char sNameBuf[DASID_SZ] = {'\0'};
	
	for(size_t d = 0; d < uDims; ++d)
	{
		DasDim* pDim = (DasDim*) DasDs_dimAt(pDs, d, DASDIMTYPE_DATA);
		size_t uVars = DasDim_numVars(pDim);
		for(size_t v = 0; v < uVars; ++v){
			DasVar* pVar = (DasVar*) DasDim_varAt(pDim, v);

			nRet = makeCdfVar(pCtx, pDim, pVar, nDsRank, aDsShape, sNameBuf);
			if(nRet != DAS_OKAY)
				return nRet;

			nRet = writeVarProps(pCtx, pDim, pVar, pCdfCoords, uCoords);
			if(nRet != DAS_OKAY)
				return nRet;

			/* CDF has no datasets, so we have to tag individual data 
			   variables in the dataset with the group member ship attribute.
			   Not on coordinates: one coordinate variable can serve datasets
			   in different groups (think shared frequency tables). */
			if(DasDs_group(pDs)[0] != '\0'){
				nRet = writeVarStrAttr(pCtx, DasVar_cdfId(pVar), "plotGroup", DasDs_group(pDs));
				if(nRet != DAS_OKAY)
					return nRet;
			}
		}
	}

	return DAS_OKAY;
}

/* ************************************************************************* */
/* Writing data to the CDF */

int64_t* g_pTimeValBuf = NULL;
size_t g_uTimeBufLen = 0;

const uint8_t* _structToTT2k(const uint8_t* pData, size_t uTimes)
{
	if(g_uTimeBufLen < uTimes){
		if(g_pTimeValBuf != NULL){
			free(g_pTimeValBuf);
		}
		g_pTimeValBuf = (int64_t*)calloc(uTimes, sizeof(int64_t));
	}

	const DasTime* pTimes = (const DasTime*)pData;
	for(size_t u = 0; u < uTimes; ++u){
		g_pTimeValBuf[u] = DasTime_toTt2k(pTimes + u);
	}
	return (const uint8_t*)g_pTimeValBuf;
}

const uint8_t* _valueToTT2k(
	const uint8_t* pData, size_t uTimes, das_vt vt, DasUnits units
){
	if(g_uTimeBufLen < uTimes){
		if(g_pTimeValBuf != NULL){
			free(g_pTimeValBuf);
		}
		g_pTimeValBuf = (int64_t*)calloc(uTimes, sizeof(int64_t));
	}

	/* Just handle doubles for now, that's the most common time type */
	const double* pDblSrc = NULL;
	switch(vt){
	case DASVT_DOUBLE:
		/* TODO: Check endianness here! */
		pDblSrc = (const double*)pData;
		for(size_t u = 0; u < uTimes; ++u){
			g_pTimeValBuf[u] = DasUnits_convert(pDblSrc[u], units, DASUNITS_TT2000);
		}
		return (const uint8_t*)g_pTimeValBuf;

	default:
		daserrf(DASERR_NOTIMP, "Add conversion for epoch based from type %s", dasvt_name(vt));
		return NULL;
	}
}

/* One string per record, each copied into a blank padded slot of the CDF
   string width.  Longer values are cut to fit, with a warning.  Used for
   all text, fixed width or not.  One-off check 2026-10-30: a hand made
   stream with an itemBytes="8" utf8 <bytes> field came out as CDF_CHAR 8
   with the right values; before, it was CDF_UINT1 holding the first byte
   of each record. */
static das_errcode _writeRecVaryText(
	struct context* pCtx, DasVar* pVar, DasAry* pAry, ptrdiff_t nRecs
){
	CDFstatus iStatus; /* Used by the CDF_MAD macro */

	size_t uWidth = (size_t)DasVar_cdfPadLen(pVar);
	char* pPad = (char*)malloc((size_t)nRecs * uWidth);
	if(pPad == NULL)
		return daserrf(PERR, "Couldn't allocate %zu bytes", (size_t)nRecs * uWidth);
	memset(pPad, ' ', (size_t)nRecs * uWidth);

	das_vt vt = DasAry_vt(pAry);
	size_t uCut = 0;
	for(ptrdiff_t i = 0; i < nRecs; ++i){
		ptrdiff_t nLen = 0;
		const char* pStr = (const char*)DasAry_valsIn(pAry, vt, DAS_ADDR1(i), &nLen);
		if(pStr == NULL){ free(pPad); return PERR; }
		const char* pEnd = (const char*)memchr(pStr, '\0', (size_t)nLen);
		size_t uChars = (pEnd != NULL) ? (size_t)(pEnd - pStr) : (size_t)nLen;
		if(uChars > uWidth){ uChars = uWidth; ++uCut; }
		memcpy(pPad + (size_t)i * uWidth, pStr, uChars);
	}
	if(uCut > 0){
		char sName[CDF_VAR_NAME_LEN256 + 1] = {'\0'};
		CDFgetzVarName(pCtx->nCdfId, DasVar_cdfId(pVar), sName);
		daslog_warnf("%zu value(s) of %s were longer than cdfCharLen=%zu "
			"and were truncated", uCut, sName, uWidth);
	}

	static const long indices[DASIDX_MAX]  = {0,0,0,0, 0,0,0,0};
	static const long intervals[DASIDX_MAX] = {1,1,1,1, 1,1,1,1};
	static const long counts[DASIDX_MAX]    = {0,0,0,0, 0,0,0,0};

	bool bOkay = !CDF_MAD(CDFhyperPutzVarData(
		pCtx->nCdfId, DasVar_cdfId(pVar), DasVar_cdfStart(pVar), (long)nRecs, 1,
		indices, counts, intervals, pPad
	));
	free(pPad);
	if(!bOkay) return PERR;

	DasVar_cdfIncStart(pVar, nRecs);
	pCtx->nRecsOut += nRecs;
	return DAS_OKAY;
}

das_errcode _writeRecVaryAry(struct context* pCtx, DasVar* pVar, DasAry* pAry)
{
	CDFstatus iStatus; /* Used by the CDF_MAD macro */

	CDFid nCdfId = pCtx->nCdfId;

	/* It's possible that we didn't get any data, for example when
	   a header is sent, but no actual values.  If so just return okay.
	*/
	if(DasAry_size(pAry) == 0){
		daslog_debugf("No more data to write for array %s", DasAry_id(pAry));
		return DAS_OKAY;
	}

	static const long indices[DASIDX_MAX]  = {0,0,0,0, 0,0,0,0};
	static const long intervals[DASIDX_MAX] = {1,1,1,1, 1,1,1,1};
	long counts[DASIDX_MAX]                 = {0,0,0,0, 0,0,0,0};
	ptrdiff_t aShape[DASIDX_MAX]            = DASIDX_INIT_BEGIN;

	size_t uElSize = 0;
	size_t uElements = 0;
	size_t uTotal = 0;
	const uint8_t* pData = DasAry_data(pAry, &uElSize, &uElements);
	
	if(pData == NULL)
		return PERR;

	/* Hook in time conversion conversion.  If we see DASVT_TIME, that's a structure, and
	   it needs to be re-written to TT2K, if we see */

	if(DasAry_vt(pAry) == DASVT_TIME)
		pData = _structToTT2k(pData, uElements);
	else if( 
		DasUnits_isTimePoint(DasAry_units(pAry)) && 
		(DasAry_vt(pAry) != DASVT_LONG) && 
		(DasAry_units(pAry) != DASUNITS_TT2000)
	)
		pData = _valueToTT2k(pData, uElements, DasAry_vt(pAry), DasAry_units(pAry));

	int nRank = DasAry_shape(pAry, aShape);

	if((DasVar_cdfPadLen(pVar) > 0)&&(nRank == 2))
		return _writeRecVaryText(pCtx, pVar, pAry, aShape[0]);

	/* The array below keeps a composite's internal indexes as separate
	   dimensions but the CDF variable has them collapsed to one (see
	   DasVar_cdfNonRecDims), so the trailing counts collapse the same way. */
	int nIntrRank = 0;
	if(DasVar_vt(pVar) == DASVT_COMP){
		ptrdiff_t aIntr[DASIDX_MAX] = {0};
		nIntrRank = DasVar_intrShape(pVar, aIntr);
	}
	int nExtRank = nRank - nIntrRank;

	uTotal = aShape[0];
	for(int r = 1; r < nExtRank; ++r){
		counts[r-1] = aShape[r];
		uTotal *= aShape[r];
	}
	if(nIntrRank > 0){
		long nComps = 1;
		for(int r = nExtRank; r < nRank; ++r) nComps *= aShape[r];
		uTotal *= nComps;
		if(nComps > 1) counts[nExtRank - 1] = nComps;
	}

	assert(uTotal == uElements);

	if(CDF_MAD(CDFhyperPutzVarData(
		nCdfId,
		DasVar_cdfId(pVar),
		DasVar_cdfStart(pVar), /* record start */
		(long) aShape[0],
		1,
		indices,
		counts,
		intervals,
		pData
	)))
		return PERR;

	DasVar_cdfIncStart(pVar, aShape[0]);

	pCtx->nRecsOut += aShape[0];

	return DAS_OKAY;
}

das_errcode putAllData(struct context* pCtx, int nDsRank, ptrdiff_t* pDsShape, DasVar* pVar)
{
	/* Take a short cut for array backed variables.  A NULL array is the
	   answer for anything that computes its values, not a failure. */
	DasAry* pAry = DasVar_ary(pVar);   /* Does not copy data */
	if(pAry != NULL){

		if(_writeRecVaryAry(pCtx, pVar, pAry) != DAS_OKAY)
			return PERR;
	}
	else{

		/* For binaryOps and Sequences, calculate the values now.  Since none of the
		   degenerate indexes are saved to CDF "punch out" the degenerate indexes
		   with a max range of just 1 */

		ptrdiff_t aMin[DASIDX_MAX] = DASIDX_INIT_BEGIN;
		ptrdiff_t aMax[DASIDX_MAX] = DASIDX_INIT_BEGIN;

		for(int r = 0; r < nDsRank; ++r){
			if(pDsShape[r] <= 0)
				return daserrf(PERR, "Ragged datasets are not yet supported");
			
			if(DasVar_isDegenerate(pVar, r)){
				aMax[r] = 1;
				assert(r > 0); /* Can't be degenerate in the streaming index at this point */
			}
			else
				aMax[r] = pDsShape[r];
		}

		/* A potentially long calculation.... */
		DasAry* pAry = new_DasAry_subsetQube(pVar, nDsRank, aMin, aMax, NULL);

		if(_writeRecVaryAry(pCtx, pVar, pAry) != DAS_OKAY)
			return PERR;

		dec_DasAry(pAry);  /* Delete the temporary array */		
	}
	return DAS_OKAY;
}

/* Assuming all variables were setup above, now write a bunch of data to the CDF */
das_errcode writeAndClearData(DasDs* pDs, struct context* pCtx)
{
	ptrdiff_t aDsShape[DASIDX_MAX] = DASIDX_INIT_UNUSED;
	int nDsRank = DasDs_shape(pDs, aDsShape);
	daslog_infof("Writing %zu records for dataset %s,%s", 
		aDsShape[0], DasDs_group(pDs), DasDs_name(pDs)
	);

	/* Write all the data first.  Don't clear arrays as you go because
	   binary-op variables might depend on them! */

	for(int iType = DASDIMTYPE_COORD; iType <= DASDIMTYPE_DATA; ++iType){  /* Coord & Data */

		size_t uDims = DasDs_numDims(pDs, iType);                   /* All Dimensions */
		for(size_t uD = 0; uD < uDims; ++uD){

			DasDim* pDim = (DasDim*)DasDs_dimAt(pDs, uD, iType); /* All Variables */
			size_t uVars = DasDim_numVars(pDim);

			for(size_t uV = 0; uV < uVars; ++uV){
				DasVar* pVar = (DasVar*) DasDim_varAt(pDim, uV);

				if(DasVar_isDegenerate(pVar, 0))  /* var is not record varying */
					continue;

				if(putAllData(pCtx, nDsRank, aDsShape, pVar) != DAS_OKAY)
					return PERR;
			}
		}
	}

	/* The accumulation buffers are spent now.  DasDs_clearIdx0 knows which
	   arrays vary in the streaming index, so there is nothing for this file to
	   tag or remember. */
	DasDs_clearIdx0(pDs);

	return DAS_OKAY;
}

/* ************************************************************************* */

das_errcode onData(DasDs* pDs, int nPktId, void* pUser)
{
	struct context* pCtx = (struct context*)pUser;

	/* Just let the data accumulate in the arrays unless we've hit
	   our memory limit, then hyperput it */

	if(daslog_level() <= DASLOG_DEBUG){

		char sBuf[128] = {'\0'};
		ptrdiff_t aShape[DASIDX_MAX] = DASIDX_INIT_UNUSED;
		
		int nRank = DasDs_shape(pDs, aShape);
		dasshape_info(aShape, nRank, nRank, sBuf, 127);

		daslog_debugf("Dataset %s shape is now: %s", DasDs_name(pDs), sBuf);
		daslog_debugf("Dataset memory alloc:   %zu bytes", DasDs_memOwned(pDs));
		daslog_debugf("Dataset memory used:    %zu bytes", DasDs_memUsed(pDs));
		daslog_debugf("Dataset memory indexed: %zu bytes", DasDs_memIndexed(pDs));
	}

	if(DasDs_memUsed(pDs) > pCtx->uFlushSz)
		return writeAndClearData(pDs, pCtx);

	return DAS_OKAY;
}

/* ************************************************************************* */
das_errcode onComment(DasStream* pSd, const DasComment* pComment, void* pUser)
{
	/* Don't care about comments, for now */
	return DAS_OKAY;
}

/* ************************************************************************* */
/* Write what arrived, even if the input ended on an exception, then report
   the exception.  "No data" is not a failure. */
das_errcode onClose(DasStream* pSd, const DasExcept* pExcept, void* pUser)
{
	struct context* pCtx = (struct context*)pUser;

	/* Loop over all the datasets in the stream and make sure they are flushed */
	DasDesc* pDesc = NULL;
	while((pSd != NULL)&&((pDesc = DasStream_nextDesc(pSd, pDesc, DASDESCTYPE_DS)) != NULL)){
		if(writeAndClearData((DasDs*)pDesc, pCtx) != DAS_OKAY)
			return PERR;
	}

	if((pExcept == NULL)||(DasExcept_type(pExcept) == DASEXCEPTTYPE_NO_DATA))
		return DAS_OKAY;

	daslog_errorf("Input stream ended with %s: %s", DasExcept_typeStr3(pExcept),
		DasExcept_msg(pExcept));
	return PERR;
}

/* helpers ****************************************************************** */

/* autogenerate a CDF file name from just the download time */

void _addTimeStampName(char* sDest, size_t uDest)
{
	char sTmp[LOC_PATH_LEN] = {'\0'};
	DasTime dt; DasTime_now(&dt);
	snprintf(sTmp, LOC_PATH_LEN - 1, "%s%cparsed_at_%04d-%02d-%02dT%02d-%02d-%06.3f.cdf", 
		sDest, DASFS_SEPC, dt.year, dt.month, dt.mday, dt.hour, dt.minute, dt.second
	);
	strncpy(sDest, sTmp, uDest - 1);
}

das_errcode _addSourceName(char* sDest, size_t uDest, const char* sInFile)
{
	char* pSep = strrchr(sInFile, DASFS_SEPC);
#ifdef _WIN32
	/* Windows takes either separator, examples/ex12.d3t is a valid path */
	char* pFwd = strrchr(sInFile, '/');
	if((pFwd != NULL)&&((pSep == NULL)||(pFwd > pSep)))
		pSep = pFwd;
#endif
	if(pSep != NULL)
		sInFile = pSep + 1;

	if(sInFile[0] == '\0')
		return daserrf(PERR, "Input filename was empty (or was just a directory part)");

	/* If ends in some other extension, change it to .cdf */
	char* pDot = strrchr(sInFile, '.');
	char sTmp1[LOC_PATH_LEN] = {'\0'};
	if(pDot != NULL){
		strncpy(sTmp1, sInFile, LOC_PATH_LEN-1);
		pDot = strrchr(sTmp1, '.');
		*pDot = '\0';
		sInFile = sTmp1;
	}

	char sTmp2[LOC_PATH_LEN] = {'\0'};
	snprintf(sTmp2, LOC_PATH_LEN - 1, "%s%c%s.cdf", sDest, DASFS_SEPC, sInFile);

	strncpy(sDest, sTmp2, uDest - 1);

	return DAS_OKAY;
}

/* ************************************************************************* */

das_errcode writeFileToStdout(const char* sFile)
{
	FILE* pIn = fopen(sFile, "rb");
	if(pIn == NULL)
		return daserrf(PERR, "Can not read source file %s.", sFile);
	
	char buffer[65536];
	size_t uRead = 0;

	while( (uRead = fread(buffer, sizeof(char), 65536, pIn)) > 0){
		if(uRead != fwrite(buffer, sizeof(char), uRead, stdout)){
			daserrf(PERR, "Error writing %s to stdout", sFile);
			fclose(pIn);
			return PERR;
		} 
	}

	fclose(pIn);
	return DAS_OKAY;
}

/* ************************************************************************* */
/* Filter mode scratch space

   libcdf can only write to a named file, so with no -o the CDF is built on
   disk and then copied to stdout.  The names are kept at file scope so that
   every way out of the program can clear them, signals included.  A web
   server stops this program each time a client drops a download, and what
   is left behind then piles up in a directory nobody looks at.
*/
static char g_sScratchFile[LOC_PATH_LEN] = {'\0'};
#ifndef _WIN32
static char g_sScratchDir[LOC_PATH_LEN] = {'\0'};
#endif

/* This program opens a handful of files, see _rmScratch() */
#define SCRATCH_FD_END 256

/* Also runs inside a signal handler, async-signal-safe calls only */
static void _rmScratch(void)
{
#ifdef _WIN32
	if(g_sScratchFile[0] != '\0') remove(g_sScratchFile);
#else
	if((g_sScratchFile[0] != '\0') && (access(g_sScratchFile, F_OK) == 0)){
		/* Still there, so this is not the normal way out and libcdf has the
		   file open.  NFS only renames a file that is unlinked while open,
		   and the directory then can not be removed.  libcdf's descriptor
		   is not known here and CDFcloseCDF() is not signal safe, so close
		   them all.  The process is ending, and in filter mode the scratch
		   file is the only thing written besides stdout and stderr. */
		for(int nFd = 3; nFd < SCRATCH_FD_END; ++nFd) close(nFd);
		unlink(g_sScratchFile);
	}
	if(g_sScratchDir[0] != '\0') rmdir(g_sScratchDir);
#endif
}

#ifndef _WIN32
static void _onStopSignal(int nSig)
{
	_rmScratch();
	signal(nSig, SIG_DFL);  /* then end the way the signal asks, so the */
	raise(nSig);            /* parent sees the same exit status as before */
}
#endif

/* The system's place for temporary files.  Not the user directory: scratch
   files are not user state, and HOME is no promise of a writable directory.
   Service accounts commonly have a home they can not write to, and
   mod_wsgi, for one, sets HOME to it. */
static const char* _sysTmpDir(void)
{
	const char* s = NULL;
#ifdef _WIN32
	if(((s = getenv("TEMP")) != NULL) && (s[0] != '\0')) return s;
	if(((s = getenv("TMP")) != NULL) && (s[0] != '\0')) return s;
	return ".";
#else
	if(((s = getenv("TMPDIR")) != NULL) && (s[0] != '\0')) return s;
	return "/tmp";
#endif
}

/* Pick the scratch file name, in sWriteTo, and arrange for its removal.
 *
 * On POSIX systems the file goes in a new directory only this account can
 * enter (mkdtemp).  /tmp is shared, and a file there with a name that can
 * be guessed from the process ID could be planted ahead of time by someone
 * else.  Windows temporary directories are per account already.
 *
 * sTmpDir: from -t, empty for the system default
 */
static das_errcode _mkScratch(const char* sTmpDir, char* sWriteTo, size_t uLen)
{
	if(sTmpDir[0] == '\0') sTmpDir = _sysTmpDir();
	int nLen = 0;

#ifdef _WIN32
	nLen = snprintf(sWriteTo, uLen, "%s%cd3cdf-tmp-%d.cdf", sTmpDir, DASFS_SEPC, getpid());
	if((nLen < 0)||((size_t)nLen >= uLen))
		return daserrf(PERR, "Temporary directory name is too long: %s", sTmpDir);
	if(dasfs_mkdirsTo(sWriteTo) != DAS_OKAY)
		return daserrf(PERR, "Couldn't make directories to %s", sWriteTo);
#else
	char sDir[LOC_PATH_LEN] = {'\0'};
	nLen = snprintf(sDir, sizeof(sDir), "%s/d3cdf-XXXXXX", sTmpDir);
	if((nLen < 0)||((size_t)nLen >= sizeof(sDir)))
		return daserrf(PERR, "Temporary directory name is too long: %s", sTmpDir);

	/* Makes sTmpDir itself if needed, the last path component is left alone */
	if(dasfs_mkdirsTo(sDir) != DAS_OKAY)
		return daserrf(PERR, "Couldn't make directories to %s", sDir);

	if(mkdtemp(sDir) == NULL)
		return daserrf(PERR, "Couldn't make a temporary directory in %s, %s. "
			"Use -t, or set TMPDIR, to name a directory that can be written.",
			sTmpDir, strerror(errno)
		);

	nLen = snprintf(sWriteTo, uLen, "%s/out.cdf", sDir);
	if((nLen < 0)||((size_t)nLen >= uLen)){
		rmdir(sDir);
		return daserrf(PERR, "Temporary directory name is too long: %s", sTmpDir);
	}
	strncpy(g_sScratchDir, sDir, LOC_PATH_LEN - 1);
#endif

	strncpy(g_sScratchFile, sWriteTo, LOC_PATH_LEN - 1);

	atexit(_rmScratch);   /* covers return from main() and das error exits */
#ifndef _WIN32
	signal(SIGTERM, _onStopSignal);
	signal(SIGINT,  _onStopSignal);
	signal(SIGHUP,  _onStopSignal);
	signal(SIGPIPE, _onStopSignal);  /* the reader of our stdout went away */
#endif
	return DAS_OKAY;
}

/* ************************************************************************* */

int main(int argc, char** argv) 
{

	das_errcode nRet = DAS_OKAY;

	/* Exit on errors, log info messages and above */
	daslib_init(argv[0], DASERRDISP_EXIT, DASLOG_INFO, NULL);
	char sWriteTo[LOC_PATH_LEN] = {'\0'};

#if 0  /* xport: the file is now opened by new_DasXport_file() */
	FILE* pInFile = NULL;
#endif

	popts_t opts;
	
	if(parseArgs(argc, argv, &opts) != DAS_OKAY)
		return 13;

	daslog_setLevel(daslog_levelFromStr(opts.aLevel));

	/* Make room for storing the var context info */
	g_uMaxVars = 512;
	g_pVarCdfInfo = (var_cdf_info_t*) calloc(g_uMaxVars, sizeof(var_cdf_info_t));

	struct context ctx;
	memset(&ctx, 0, sizeof(struct context));
	ctx.sWriteTo = sWriteTo;
	ctx.sTpltFile = opts.aTpltFile;
	ctx.bCompress = !opts.bUncompressed;
	ctx.uFlushSz = opts.uMemThreshold;
	ctx.bIstp = !opts.bNoIstp;
	ctx.bKeepLower = opts.bKeepLower;
	ctx.pVarMap = NULL;
	ctx.bFilterVars = opts.bFilterVars;
	ctx.bCleanUp = opts.bCleanUp;
	ctx.sGlobAttr = opts.aGlobAttr;
	if(_parseAttrMap(&ctx, opts.aPropMap) != DAS_OKAY)
		return 13;

	/* Figure out where we're gonna write before potentially contacting servers */
	bool bReStream = false;
	bool bAddFileName = false;

	if(opts.aOutFile[0] != '\0'){
		/* Writing to a specific final location */
		if(dasfs_isDir(opts.aOutFile)){
			strncpy(ctx.sWriteTo, opts.aOutFile, 127);
			bAddFileName = true;
		}
		else{
			strncpy(ctx.sWriteTo, opts.aOutFile, LOC_PATH_LEN-1);
			if((nRet = dasfs_mkdirsTo(ctx.sWriteTo)) != DAS_OKAY)
				return nRet;
		}
	}
	else{
		/* Temporary write and stream.  Would love to use tmpfile here, but 
		   libcdf doesn't support it.  An empty -t means the system default. */
		if((nRet = _mkScratch(opts.aTmpDir, ctx.sWriteTo, LOC_PATH_LEN)) != DAS_OKAY)
			return nRet;
		bReStream = true;
	}

	/* Load the variable name mappings, and set var filter flag */
	if(opts.aMapFile[0] != '\0'){
		if( (ctx.pVarMap = loadVarMap(opts.aMapFile)) == NULL)
			return PERR;    /* ^-sets error message for us */
	}

#if 0  /* xport: replaced by the transport based setup below */
	/* Build one of 4 types of stream readers */
	DasCredMgr* pCreds = NULL;
	DasHttpResp res; memset(&res, 0, sizeof(DasHttpResp));
	DasIO* pIn = NULL;

	if(opts.aSource[0] == '\0'){ /* Reading from standard input */
		pIn = new_DasIO_cfile(PROG, stdin, "r");

		/* If reading from standard input, an we need a name, just use the current time */
		if(bAddFileName)
			_addTimeStampName(ctx.sWriteTo, LOC_PATH_LEN-1);
	}
	else if(
		(strncmp(opts.aSource, "http://", 7) == 0)||
		(strncmp(opts.aSource, "https://", 8) == 0)
	){

		pCreds = new_DasCredMgr();
		DasCredMgr_setStore(pCreds, opts.aCredFile);
		DasCredMgr_load(pCreds);   /* no file yet is fine */
		DasCredMgr_setPrompt(pCreds, DasCredMgr_termPrompt, NULL);

		/* Give it a connection time out of 6 seconds */
		if(!das_http_getBody(opts.aSource, "das3_cdf", pCreds, &res, 6.0)){

			if((res.nCode == 401)||(res.nCode == 403))
				return daserrf(DASERR_HTTP, "Authorization failure: %s", res.sError);
			
			if((res.nCode == 400)||(res.nCode == 404))
				return daserrf(DASERR_HTTP, "Query error: %s", res.sError);

			return daserrf(DASERR_HTTP, "Uncatorize error: %s", res.sError);
		}
		
		char sUrl[ DAS_FIELD_SZ(popts_t,aSource) ] = {'\0'};
		das_url_toStr(&(res.url), sUrl, sizeof(sUrl) - 1);
		
		if(strcmp(sUrl, opts.aSource) != 0)
			daslog_infof("Redirected to %s", sUrl);

		if(DasHttpResp_useSsl(&res))
			pIn = new_DasIO_ssl("das3_cdf", res.pSsl, "r");
		else
			pIn = new_DasIO_socket("das3_cdf", res.nSockFd, "r");

		/* If we need a filename, try to get it from the response header */
		if(bAddFileName){
			if(res.sFilename)
				_addSourceName(ctx.sWriteTo, LOC_PATH_LEN-1, res.sFilename);
			else
				_addTimeStampName(ctx.sWriteTo, LOC_PATH_LEN-1);
		}
	}
	else{
		// Just a file
		const char* sInFile = opts.aSource;
		
		if(strncmp(opts.aSource, "file://", 7) == 0)
			sInFile = opts.aSource + 7;

		pInFile = fopen(sInFile, "rb");

		if(pInFile == NULL)
			return daserrf(PERR, "Couldn't open file %s", sInFile);

		pIn = new_DasIO_cfile(PROG, pInFile, "rb");

		if(bAddFileName)
			_addSourceName(ctx.sWriteTo, LOC_PATH_LEN-1, sInFile);
	}

#else
	/* Every input becomes a transport, so one DasIO constructor serves them
	   all and only getting the bytes differs: stdin, http(s), or a file */
	DasCredMgr* pCreds = NULL;
	DasHttpResp* pRes = NULL;
	DasXport* pSrc = NULL;

	if(opts.aSource[0] == '\0'){ /* Reading from standard input */
		pSrc = new_DasXport_stdin();

		/* If reading from standard input, and we need a name, just use the current time */
		if(bAddFileName)
			_addTimeStampName(ctx.sWriteTo, LOC_PATH_LEN-1);
	}
	else if(
		(strncmp(opts.aSource, "http://", 7) == 0)||
		(strncmp(opts.aSource, "https://", 8) == 0)
	){

		pCreds = new_DasCredMgr();
		DasCredMgr_setStore(pCreds, opts.aCredFile);
		DasCredMgr_load(pCreds);   /* no file yet is fine */
		DasCredMgr_setPrompt(pCreds, DasCredMgr_termPrompt, NULL);

		/* Give it a connection time out of 6 seconds */
		pRes = new_DasHttpResp_get(opts.aSource, "das3_cdf", pCreds, 6.0);

		/* The request is answered, so a login the server took is saved now
		   and not after the stream has been read, which can take a while */
		if(!opts.bNoSaveCreds) DasCredMgr_termSave(pCreds, "das3_cdf");

		if(!DasHttpResp_isOk(pRes)){
			int nCode = DasHttpResp_code(pRes);
			const char* sErr = DasHttpResp_error(pRes);

			if((nCode == 401)||(nCode == 403))
				return daserrf(DASERR_HTTP, "Authorization failure: %s", sErr);
			
			if((nCode == 400)||(nCode == 404))
				return daserrf(DASERR_HTTP, "Query error: %s", sErr);

			return daserrf(DASERR_HTTP, "Uncategorized error: %s", sErr);
		}
		
		if(strcmp(DasHttpResp_url(pRes), opts.aSource) != 0)
			daslog_infof("Redirected to %s", DasHttpResp_url(pRes));

		pSrc = DasHttpResp_takeBody(pRes);

		/* If we need a filename, try to get it from the response header */
		if(bAddFileName){
			if(DasHttpResp_filename(pRes))
				_addSourceName(ctx.sWriteTo, LOC_PATH_LEN-1, DasHttpResp_filename(pRes));
			else
				_addTimeStampName(ctx.sWriteTo, LOC_PATH_LEN-1);
		}
	}
	else{
		/* Just a file */
		const char* sInFile = opts.aSource;
		
		if(strncmp(opts.aSource, "file://", 7) == 0)
			sInFile = opts.aSource + 7;

		if((pSrc = new_DasXport_file(sInFile, "r")) == NULL)
			return daserrf(PERR, "Couldn't open file %s", sInFile);

		if(bAddFileName)
			_addSourceName(ctx.sWriteTo, LOC_PATH_LEN-1, sInFile);
	}

	DasIO* pIn = new_DasIO(PROG, pSrc, NULL);
	if(pIn == NULL) return PERR;   /* reason already reported */

#endif

	DasIO_setModel(pIn, 3);        /* <-- Read <packet>s but model <dataset>s */
	DasIO_setAccum(pIn, true);     /* records pile up until uFlushSz, onData()
	                                  writes and clears them itself */

	/* If remove was selected try to delete the output location */
	if( opts.bRmFirst && dasfs_isFile(ctx.sWriteTo) ){
		if(remove(ctx.sWriteTo) != 0)
			return daserrf(PERR, "Could not clear destination file %s first", ctx.sWriteTo);
	}

	/* Install our handlers */
	DasIOProc handler;
	init_DasIOProc(&handler, &ctx);
	handler.onStream = onStream;
	handler.onDs     = onDataSet;
	handler.onDsData     = onData;
	handler.onComment    = onComment;
	handler.onClose      = onClose;

	DasIO_addProc(pIn, &handler);
	
	nRet = DasIO_readAll(pIn);  /* <---- RUNS ALL PROCESSING -----<<< */

	if(ctx.nCdfId != 0){
		/* Reapply any global attributes in case they were overwritten */
		if((ctx.sGlobAttr[0] != '\0')&&(nRet == DAS_OKAY))
			nRet = _addUserGAttrs(&ctx);
		CDFclose(ctx.nCdfId);
	}

#if 0  /* xport: the DasIO owns the source now, so deleting it closes it */
	if(pInFile)
		fclose(pInFile);

	if(pCreds){
		del_DasCredMgr(pCreds);
		DasHttpResp_clear(&res);
	}
#else
	del_DasIO(pIn);            /* closes the file, pipe or connection */
	del_DasHttpResp(pRes);
	del_DasCredMgr(pCreds);
#endif

	if((nRet == DAS_OKAY)&&(bReStream)){
		nRet = writeFileToStdout(ctx.sWriteTo);
		remove(ctx.sWriteTo);
	}

	/* If we didn't send any records and data are written to disk, cleanup 
	   the mostly useless CDF if asked */
	if((!bReStream) && ctx.bCleanUp && (!ctx.nRecsOut) && dasfs_isFile(ctx.sWriteTo)){
		daslog_infof("No record varying data detected, removing %s by user request", 
			ctx.sWriteTo
		);
		remove(ctx.sWriteTo);
	}

	return nRet;
};
