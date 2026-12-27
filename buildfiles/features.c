/* Not part of the library.  features.mak runs this through the preprocessor to
   get the final value of each feature.  One line for each macro in features.h:
   the name used on the make command line, then the macro.

   A file rather than a pipe since not every compiler reads stdin */

#include <das3/features.h>

DAS2C_FEATURE NET DAS2C_NET
DAS2C_FEATURE DFT DAS2C_DFT
