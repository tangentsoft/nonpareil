/*
Copyright 2026 Warren Young <https://tangentsoft.com/rpn>

Nonpareil is free software; you can redistribute it and/or modify it
under the terms of the GNU General Public License version 2 as
published by the Free Software Foundation.  Note that I am not
granting permission to redistribute or modify Nonpareil under the
terms of any later version of the General Public License.

Nonpareil is distributed in the hope that it will be useful, but
WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program (in the file "COPYING"); if not, write to the
Free Software Foundation, Inc., 59 Temple Place - Suite 330, Boston,
MA 02111, USA.

----

Headless mode for Nonpareil: Load optional MOD1 plug-ins (41C family),
type faceplate keys or raw k<NN> keycodes, and print or check the
display.  This replaces the GUI when headless flags like --keys are
given to script a run.
*/

#include <ctype.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <glib.h>
#include <gsf/gsf-infile.h>

#include "util.h"
#include "platform.h"
#include "arch.h"
#include "display.h"  /* proc.h needs segment_bitmap_t */
#include "keyboard.h"
#include "kml.h"
#include "chip.h"
#include "calcdef.h"
#include "proc.h"
#include "headless.h"

#define HEADLESS_LCD_DIGITS 12

/* Key-down length in simulated microseconds.  35 ms of wall clock at the
   old 3x rate is the click the 41 firmware accepts, including +, ÷, and
   1/X.  Those instructions run back to back; words_per_usec stays at the
   hardware rate. */
#define KEY_HOLD_US          (35 * 3 * 1000)
#define RUN_CHUNK            2000
#define DEFAULT_TIMEOUT_S    60
#define MAX_MODS             16
#define MAX_SWITCHES         16
#define MAX_KEY_SEQ          512
#define LCD_BUF              64

#define SEG_CHAR_MASK   ((1ULL << 14) - 1)  /* segments a–n */


extern char *default_path;
extern GsfInfile *open_zip_file (char *zip_fn);
extern void close_zip_file (GsfInfile *infile);


typedef struct
{
  const char *name;
  int user_keycode;   /* row/col id from .ncd <keyboard> */
  int shift_keycode;  /* 0 = unshifted, else press this key first */
} key_name_t;


#define ARRAY_LEN(a) (sizeof (a) / sizeof ((a) [0]))


/* Primary faceplate names and gold legends (HP-41C/CV/CX). Case is ignored. */
static const key_name_t key_names_41c [] =
{
  /* row 0 */
  { "ON",     1,  0  },
  { "USER",   2,  0  },
  { "PRGM",   3,  0  },
  { "ALPHA",  4,  0  },

  /* row 1 primary / gold */
  { "SIGMA+", 11, 0  },
  { "S+",     11, 0  },
  { "Σ+",     11, 0  },
  { "1/X",    12, 0  },
  { "SQRT",   13, 0  },
  { "√X",     13, 0  },
  { "LOG",    14, 0  },
  { "LN",     15, 0  },
  { "SIGMA-", 11, 31 },
  { "S-",     11, 31 },
  { "Σ-",     11, 31 },
  { "Y^X",    12, 31 },
  { "YX",     12, 31 },
  { "X^2",    13, 31 },
  { "X2",     13, 31 },
  { "10^X",   14, 31 },
  { "10X",    14, 31 },
  { "E^X",    15, 31 },
  { "EX",     15, 31 },

  /* row 2 */
  { "X<>Y",   21, 0  },
  { "XY",     21, 0  },
  { "RDOWN",  22, 0  },
  { "RDN",    22, 0  },
  { "R↓",     22, 0  },
  { "SIN",    23, 0  },
  { "COS",    24, 0  },
  { "TAN",    25, 0  },
  { "CLSIGMA",21, 31 },
  { "CLS",    21, 31 },
  { "CLΣ",    21, 31 },
  { "%",      22, 31 },
  { "ASIN",   23, 31 },
  { "SIN-1",  23, 31 },
  { "ACOS",   24, 31 },
  { "COS-1",  24, 31 },
  { "ATAN",   25, 31 },
  { "TAN-1",  25, 31 },

  /* row 3 */
  { "SHIFT",  31, 0  },
  { "XEQ",    32, 0  },
  { "STO",    33, 0  },
  { "RCL",    34, 0  },
  { "SST",    35, 0  },
  { "ASN",    32, 31 },
  { "LBL",    33, 31 },
  { "GTO",    34, 31 },
  { "BST",    35, 31 },

  /* Alpha-mode legends on the STO/RCL keys (the orange ASTO/ARCL boxes in
     the manual): SHIFT then the key, decoded by the ROM in alpha mode.
     Aliases for readability; the machine must already be in alpha mode
     (see the ALPHA token), and alpha mode stays on afterwards, as on the
     machine. */
  { "ASTO",   33, 31 },
  { "ARCL",   34, 31 },

  /* row 4 */
  { "ENTER",  41, 0  },
  { "CHS",    42, 0  },
  { "EEX",    43, 0  },
  { "BSP",    44, 0  },
  { "<-",     44, 0  },
  { "BACK",   44, 0  },
  { "CATALOG",41, 31 },
  { "CAT",    41, 31 },
  { "ISG",    42, 31 },
  { "RTN",    43, 31 },
  { "CLX",    44, 31 },
  { "CLA",    44, 31 },

  /* row 5 */
  { "-",      51, 0  },
  { "7",      52, 0  },
  { "8",      53, 0  },
  { "9",      54, 0  },
  { "X=Y?",   51, 31 },
  { "SF",     52, 31 },
  { "CF",     53, 31 },
  { "FS?",    54, 31 },

  /* row 6 */
  { "+",      61, 0  },
  { "4",      62, 0  },
  { "5",      63, 0  },
  { "6",      64, 0  },
  { "X<=Y?",  61, 31 },
  { "X≤Y?",   61, 31 },
  { "BEEP",   62, 31 },
  { "P->R",   63, 31 },
  { "P→R",    63, 31 },
  { "R->P",   64, 31 },
  { "R→P",    64, 31 },

  /* row 7 */
  { "*",      71, 0  },
  { "X",      71, 0  },
  { "×",      71, 0  },
  { "1",      72, 0  },
  { "2",      73, 0  },
  { "3",      74, 0  },
  { "X>Y?",   71, 31 },
  { "FIX",    72, 31 },
  { "SCI",    73, 31 },
  { "ENG",    74, 31 },

  /* row 8 */
  { "/",      81, 0  },
  { "÷",      81, 0  },
  { "0",      82, 0  },
  { ".",      83, 0  },
  { "RS",     84, 0  },
  { "R/S",    84, 0  },
  { "X=0?",   81, 31 },
  { "PI",     82, 31 },
  { "π",      82, 31 },
  { "LASTX",  83, 31 },
  { "LSTX",   83, 31 },
  { "VIEW",   84, 31 },
};


typedef struct
{
  const char *name;
  int digits [10];         /* user keycodes for '0'..'9', 0 if absent */
  int dot_keycode;         /* '.', 0 if absent */
  int chs_keycode;         /* CHS, 0 if absent */
  bool has_alpha;          /* supports quoted ALPHA strings */
  bool has_modules;        /* supports --mod plug-in modules */
  int clear_error_keycode; /* key pressed to clear cold-start error */
  const key_name_t *model_keys;
  size_t n_model_keys;
  const key_name_t *shared_keys;
  size_t n_shared_keys;
} key_profile_t;


static const key_name_t key_names_classic_shared [] =
{
  { "ENTER", 41, 0 },
  { "CHS",   42, 0 },
  { "EEX",   43, 0 },
  { "CLX",   44, 0 },
  { "-",     51, 0 },
  { "+",     61, 0 },
  { "*",     71, 0 },
  { "X",     71, 0 },
  { "×",     71, 0 },
  { "/",     81, 0 },
  { "÷",     81, 0 },
  { ".",     83, 0 },
};

static const key_name_t key_names_woodstock_shared [] =
{
  { "ENTER", 31, 0 },
  { "CHS",   32, 0 },
  { "EEX",   33, 0 },
  { "CLX",   34, 0 },
  { "-",     41, 0 },
  { "+",     51, 0 },
  { "*",     61, 0 },
  { "X",     61, 0 },
  { "×",     61, 0 },
  { "/",     71, 0 },
  { "÷",     71, 0 },
  { ".",     73, 0 },
};

static const key_name_t key_names_19c_shared [] =
{
  { "F",     16, 0 },
  { "ENTER", 21, 0 },
  { "CHS",   22, 0 },
  { "EEX",   23, 0 },
  { "CLX",   24, 0 },
  { "G",     25, 0 },
  { "-",     31, 0 },
  { "+",     41, 0 },
  { "STO",   45, 0 },
  { "*",     51, 0 },
  { "X",     51, 0 },
  { "×",     51, 0 },
  { "RCL",   55, 0 },
  { "/",     61, 0 },
  { "÷",     61, 0 },
  { ".",     63, 0 },
};

static const key_name_t key_names_voyager_shared [] =
{
  { "/",     10, 0 },
  { "÷",     10, 0 },
  { "CHS",   16, 0 },
  { "*",     20, 0 },
  { "X",     20, 0 },
  { "×",     20, 0 },
  { "EEX",   26, 0 },
  { "-",     30, 0 },
  { "R/S",   31, 0 },
  { "RS",    31, 0 },
  { "RDN",   33, 0 },
  { "RDOWN", 33, 0 },
  { "X<>Y",  34, 0 },
  { "CLX",   35, 0 },
  { "BSP",   35, 0 },
  { "ENTER", 36, 0 },
  { "+",     40, 0 },
  { "ON",    41, 0 },
  { "F",     42, 0 },
  { "G",     43, 0 },
  { "STO",   44, 0 },
  { "RCL",   45, 0 },
  { ".",     48, 0 },
};

static const key_name_t key_names_16c_shared [] =
{
  { "/",     10, 0 },
  { "÷",     10, 0 },
  { "*",     20, 0 },
  { "X",     20, 0 },
  { "×",     20, 0 },
  { "-",     30, 0 },
  { "R/S",   31, 0 },
  { "RS",    31, 0 },
  { "RDN",   33, 0 },
  { "RDOWN", 33, 0 },
  { "X<>Y",  34, 0 },
  { "BSP",   35, 0 },
  { "CLX",   35, 43 },
  { "ENTER", 36, 0 },
  { "+",     40, 0 },
  { "ON",    41, 0 },
  { "F",     42, 0 },
  { "G",     43, 0 },
  { "STO",   44, 0 },
  { "RCL",   45, 0 },
  { ".",     48, 0 },
  { "CHS",   49, 0 },
  { "EEX",   49, 42 },
};

static const key_name_t key_names_12c [] =
{
  /* row 1 */
  { "N",        11, 0  },
  { "AMORT",    11, 42 },
  { "12X",      11, 43 },
  { "12×",      11, 43 },
  { "I",        12, 0  },
  { "INT",      12, 42 },
  { "12/",      12, 43 },
  { "12DIV",    12, 43 },
  { "12÷",      12, 43 },
  { "PV",       13, 0  },
  { "NPV",      13, 42 },
  { "CF0",      13, 43 },
  { "PMT",      14, 0  },
  { "RND",      14, 42 },
  { "CFJ",      14, 43 },
  { "FV",       15, 0  },
  { "IRR",      15, 42 },
  { "NJ",       15, 43 },
  { "DATE",     16, 43 },
  { "BEG",      17, 43 },
  { "END",      18, 43 },
  { "MEM",      19, 43 },

  /* row 2 */
  { "Y^X",      21, 0  },
  { "YX",       21, 0  },
  { "PRICE",    21, 42 },
  { "SQRT",     21, 43 },
  { "√X",       21, 43 },
  { "1/X",      22, 0  },
  { "YTM",      22, 42 },
  { "E^X",      22, 43 },
  { "EX",       22, 43 },
  { "%T",       23, 0  },
  { "SL",       23, 42 },
  { "LN",       23, 43 },
  { "D%",       24, 0  },
  { "DELTA%",   24, 0  },
  { "Δ%",       24, 0  },
  { "SOYD",     24, 42 },
  { "FRAC",     24, 43 },
  { "%",        25, 0  },
  { "DB",       25, 42 },
  { "INTG",     25, 43 },
  { "DDYS",     26, 43 },
  { "DELTADYS", 26, 43 },
  { "ΔDYS",     26, 43 },
  { "D.MY",     27, 43 },
  { "M.DY",     28, 43 },
  { "XW",       29, 43 },
  { "WMEAN",    29, 43 },

  /* row 3 */
  { "P/R",      31, 42 },
  { "PSE",      31, 43 },
  { "SST",      32, 0  },
  { "CLSIGMA",  32, 42 },
  { "CLΣ",      32, 42 },
  { "CLPRGM",   33, 42 },
  { "GTO",      33, 43 },
  { "BST",      32, 43 },
  { "CLFIN",    34, 42 },
  { "FIN",      34, 42 },
  { "X<=Y",     34, 43 },
  { "X≤Y",      34, 43 },
  { "CLREG",    35, 42 },
  { "REG",      35, 42 },
  { "X=0",      35, 43 },
  { "CLPREFIX", 36, 42 },
  { "PREFIX",   36, 42 },
  { "LSTX",     36, 43 },
  { "LASTX",    36, 43 },
  { "N!",       39, 43 },
  { "FACT",     39, 43 },

  /* row 4 */
  { "MEAN",     47, 43 },
  { "S",        48, 43 },
  { "STDEV",    48, 43 },
  { "SIGMA+",   49, 0  },
  { "S+",       49, 0  },
  { "Σ+",       49, 0  },
  { "SIGMA-",   49, 43 },
  { "S-",       49, 43 },
  { "Σ-",       49, 43 },
};

static const key_name_t key_names_16c [] =
{
  { "A",        11, 0  },
  { "B",        12, 0  },
  { "C",        13, 0  },
  { "D",        14, 0  },
  { "E",        15, 0  },
  { "FHEX",     16, 0  },
  { "HEX",      23, 0  },
  { "DEC",      24, 0  },
  { "OCT",      25, 0  },
  { "BIN",      26, 0  },
  { "XOR",      10, 42 },
  { "AND",      20, 42 },
  { "NOT",      30, 42 },
  { "OR",       40, 42 },
  { "CLPRGM",   33, 42 },
  { "CLREG",    34, 42 },
  { "CLPREFIX", 35, 42 },
  { "LSTX",     36, 43 },
  { "LASTX",    36, 43 },
  { "WSIZE",    44, 42 },
  { "FLOAT",    45, 42 },
  { "MEM",      47, 42 },
  { "STATUS",   48, 42 },
};

static const key_name_t key_names_11c_15c [] =
{
  { "SQRT",     11, 0  },
  { "√X",       11, 0  },
  { "X^2",      11, 43 },
  { "E^X",      12, 0  },
  { "EX",       12, 0  },
  { "LN",       12, 43 },
  { "10^X",     13, 0  },
  { "LOG",      13, 43 },
  { "Y^X",      14, 0  },
  { "YX",       14, 0  },
  { "%",        14, 43 },
  { "1/X",      15, 0  },
  { "ABS",      16, 43 },
  { "FIX",      17, 42 },
  { "DEG",      17, 43 },
  { "SCI",      18, 42 },
  { "RAD",      18, 43 },
  { "ENG",      19, 42 },
  { "GRD",      19, 43 },
  { "SST",      21, 0  },
  { "LBL",      21, 42 },
  { "BST",      21, 43 },
  { "GTO",      22, 0  },
  { "SIN",      23, 0  },
  { "ASIN",     23, 43 },
  { "COS",      24, 0  },
  { "ACOS",     24, 43 },
  { "TAN",      25, 0  },
  { "ATAN",     25, 43 },
  { "PI",       26, 43 },
  { "π",        26, 43 },
  { "PSE",      31, 42 },
  { "P/R",      31, 43 },
  { "GSB",      32, 0  },
  { "CLSIGMA",  32, 42 },
  { "RTN",      32, 43 },
  { "CLPRGM",   33, 42 },
  { "RUP",      33, 43 },
  { "CLREG",    34, 42 },
  { "RND",      34, 43 },
  { "CLPREFIX", 35, 42 },
  { "LSTX",     36, 43 },
  { "LASTX",    36, 43 },
  { "FRAC",     44, 42 },
  { "INT",      44, 43 },
  { "USER",     45, 42 },
  { "MEM",      45, 43 },
  { "X!",       47, 42 },
  { "FACT",     47, 42 },
  { "MEAN",     47, 43 },
  { "SIGMA+",   49, 0  },
  { "SIGMA-",   49, 43 },
};

static const key_name_t key_names_topcat_shared [] =
{
  { "ENTER", -21, 0 },
  { "CHS",   -22, 0 },
  { "/",     -24, 0 },
  { "÷",     -24, 0 },
  { "*",     -35, 0 },
  { "X",     -35, 0 },
  { "×",     -35, 0 },
  { "-",     -45, 0 },
  { "CLX",   -51, 0 },
  { "+",     -55, 0 },
  { ".",     -62, 0 },
};

static const key_name_t key_names_91 [] =
{
  { "F",   44,  0 },
  { "EEX", -23, 0 },
  { "STO", -31, 0 },
  { "RCL", -41, 0 },
};

static const key_name_t key_names_92 [] =
{
  { "F",   41,  0 },
  { "G",   42,  0 },
  { "EEX", -22, 41 },
  { "STO", -31, 0 },
  { "RCL", -41, 0 },
};

static const key_name_t key_names_97 [] =
{
  { "F",   16,  0 },
  { "STO", 35,  0 },
  { "RCL", 36,  0 },
  { "EEX", -23, 0 },
};


static const key_profile_t profile_41c =
{
  "41C",
  { 82, 72, 73, 74, 62, 63, 64, 52, 53, 54 },
  83, 42,
  true, true, 41,
  key_names_41c, ARRAY_LEN (key_names_41c),
  NULL, 0
};

static const key_profile_t profile_classic =
{
  "Classic",
  { 82, 72, 73, 74, 62, 63, 64, 52, 53, 54 },
  83, 42,
  false, false, 44,
  NULL, 0,
  key_names_classic_shared, ARRAY_LEN (key_names_classic_shared)
};

static const key_profile_t profile_woodstock =
{
  "Woodstock",
  { 72, 62, 63, 64, 52, 53, 54, 42, 43, 44 },
  73, 32,
  false, false, 34,
  NULL, 0,
  key_names_woodstock_shared, ARRAY_LEN (key_names_woodstock_shared)
};

static const key_profile_t profile_19c =
{
  "19C",
  { 62, 52, 53, 54, 42, 43, 44, 32, 33, 34 },
  63, 22,
  false, false, 24,
  NULL, 0,
  key_names_19c_shared, ARRAY_LEN (key_names_19c_shared)
};

static const key_profile_t profile_voyager =
{
  "Voyager",
  { 47, 37, 38, 39, 27, 28, 29, 17, 18, 19 },
  48, 16,
  false, false, 35,
  NULL, 0,
  key_names_voyager_shared, ARRAY_LEN (key_names_voyager_shared)
};

static const key_profile_t profile_12c =
{
  "12C",
  { 47, 37, 38, 39, 27, 28, 29, 17, 18, 19 },
  48, 16,
  false, false, 35,
  key_names_12c, ARRAY_LEN (key_names_12c),
  key_names_voyager_shared, ARRAY_LEN (key_names_voyager_shared)
};

static const key_profile_t profile_11c_15c =
{
  "11C/15C",
  { 47, 37, 38, 39, 27, 28, 29, 17, 18, 19 },
  48, 16,
  false, false, 35,
  key_names_11c_15c, ARRAY_LEN (key_names_11c_15c),
  key_names_voyager_shared, ARRAY_LEN (key_names_voyager_shared)
};

static const key_profile_t profile_16c =
{
  "16C",
  { 47, 37, 38, 39, 27, 28, 29, 17, 18, 19 },
  48, 49,
  false, false, 35,
  key_names_16c, ARRAY_LEN (key_names_16c),
  key_names_16c_shared, ARRAY_LEN (key_names_16c_shared)
};

static const key_profile_t profile_91 =
{
  "91",
  { -61, -52, -53, -54, -42, -43, -44, -32, -33, -34 },
  -62, -22,
  false, false, -51,
  key_names_91, ARRAY_LEN (key_names_91),
  key_names_topcat_shared, ARRAY_LEN (key_names_topcat_shared)
};

static const key_profile_t profile_92 =
{
  "92",
  { -61, -52, -53, -54, -42, -43, -44, -32, -33, -34 },
  -62, -22,
  false, false, -51,
  key_names_92, ARRAY_LEN (key_names_92),
  key_names_topcat_shared, ARRAY_LEN (key_names_topcat_shared)
};

static const key_profile_t profile_97 =
{
  "97",
  { -61, -52, -53, -54, -42, -43, -44, -32, -33, -34 },
  -62, -22,
  false, false, -51,
  key_names_97, ARRAY_LEN (key_names_97),
  key_names_topcat_shared, ARRAY_LEN (key_names_topcat_shared)
};


static const key_profile_t *select_key_profile (calcdef_t *calcdef)
{
  const char *model = calcdef_get_model_name (calcdef);
  switch ((platform_t) calcdef_get_platform (calcdef))
    {
    case PLATFORM_COCONUT:
      return & profile_41c;
    case PLATFORM_CLASSIC:
    case PLATFORM_HAWKEYE:
      return & profile_classic;
    case PLATFORM_WOODSTOCK:
    case PLATFORM_SPICE:
      return & profile_woodstock;
    case PLATFORM_CLYDE:
      return & profile_19c;
    case PLATFORM_TOPCAT:
      if (model && strcasecmp (model, "91") == 0)
	return & profile_91;
      if (model && strcasecmp (model, "92") == 0)
	return & profile_92;
      return & profile_97;
    case PLATFORM_VOYAGER:
      if (model && strcasecmp (model, "12C") == 0)
	return & profile_12c;
      if (model && strcasecmp (model, "16C") == 0)
	return & profile_16c;
      if (model && (strcasecmp (model, "11C") == 0 ||
		    strncasecmp (model, "15C", 3) == 0))
	return & profile_11c_15c;
      return & profile_voyager;
    default:
      return NULL;
    }
}


static const int digit_keycodes [10] =
  { 82, 72, 73, 74, 62, 63, 64, 52, 53, 54 };


/* Blue alpha legends under the keys (uppercase). Space is the 0 key. */
static int alpha_keycode (unsigned char ch)
{
  if (ch >= 'a' && ch <= 'z')
    ch = (unsigned char) (ch - 'a' + 'A');
  if (ch >= 'A' && ch <= 'E')
    return 11 + (ch - 'A');
  if (ch >= 'F' && ch <= 'J')
    return 21 + (ch - 'F');
  if (ch >= 'K' && ch <= 'M')
    return 32 + (ch - 'K');
  if (ch == 'N')
    return 41;
  if (ch == 'O')
    return 42;
  if (ch == 'P')
    return 43;
  if (ch >= 'Q' && ch <= 'T')
    return 51 + (ch - 'Q');
  if (ch >= 'U' && ch <= 'X')
    return 61 + (ch - 'U');
  if (ch == 'Y')
    return 71;
  if (ch == 'Z')
    return 72;
  if (ch == '=')
    return 73;
  if (ch == '?')
    return 74;
  if (ch == ' ')
    return 82;  /* blue SPACE on 0 */
  if (ch >= '0' && ch <= '9')
    return digit_keycodes [ch - '0'];
  if (ch == ',')
    return 83;  /* unshifted '.' key produces ',' in ALPHA */
  return -1;
}


/* Shifted (gold) ASCII legends in ALPHA mode, verified against the 41CX ROM. */
static int shifted_alpha_keycode (unsigned char ch)
{
  static const struct
  {
    unsigned char ch;
    int keycode;
  } tab [] =
  {
    { '-', 51 },  /* Q / '-' */
    { '+', 61 },  /* U / '+' */
    { '*', 71 },  /* Y / '*' */
    { '/', 81 },  /* '/' */
    { '%', 22 },  /* RDOWN */
    { '<', 24 },  /* COS */
    { '>', 25 },  /* TAN */
    { '^', 41 },  /* ENTER */
    { '$', 43 },  /* EEX */
    { '.', 83 },  /* '.' */
  };
  size_t i;
  for (i = 0; i < sizeof (tab) / sizeof (tab [0]); i++)
    {
      if (tab [i].ch == ch)
	return tab [i].keycode;
    }
  return -1;
}


static const key_name_t *lookup_key_in_table (const key_name_t *tab,
					      size_t n,
					      const char *tok)
{
  size_t i;
  for (i = 0; i < n; i++)
    {
      if (strcasecmp (tok, tab [i].name) == 0)
	return & tab [i];
    }
  return NULL;
}


static const key_name_t *lookup_key (const key_profile_t *prof,
				     const char *tok)
{
  const key_name_t *kn;
  kn = lookup_key_in_table (prof->model_keys, prof->n_model_keys, tok);
  if (kn)
    return kn;
  return lookup_key_in_table (prof->shared_keys, prof->n_shared_keys, tok);
}


typedef struct
{
  char *path;
  int port;   /* 0 = auto */
} mod_arg_t;


typedef struct
{
  int number;
  int pos;
} switch_arg_t;


typedef struct
{
  int keycode;
  int shift_keycode;  /* 0 = unshifted, else expand to shift then key */
} key_step_t;


typedef struct
{
  int digit_count;
  segment_bitmap_t segments [MAX_DIGIT_POSITION];
} lcd_state_t;


static lcd_state_t lcd;


static void headless_display_update (void *ref UNUSED,
				   int digit_count,
				   segment_bitmap_t *segments)
{
  int i;
  lcd.digit_count = digit_count;
  for (i = 0; i < digit_count && i < MAX_DIGIT_POSITION; i++)
    lcd.segments [i] = segments [i];
}


static void drain_display (void)
{
  while (g_main_context_pending (NULL))
    g_main_context_iteration (NULL, FALSE);
}


static void pump_display (sim_t *sim)
{
  sim_get_display_update (sim);
  drain_display ();
}


/* Instructions corresponding to us microseconds at the hardware rate. */
static int insts_for_us (sim_t *sim, int us)
{
  calcdef_t *calcdef = sim_get_calcdef (sim);
  arch_info_t *arch = get_arch_info ((arch_t) calcdef_get_arch (calcdef));
  double words_per_usec;
  int n;

  if (! arch || arch->word_length <= 0 || us <= 0)
    return 1;
  words_per_usec = calcdef_get_clock_frequency (calcdef) /
		   (1.0e6 * arch->word_length);
  n = (int) (us * words_per_usec + 0.5);
  if (n < 1)
    n = 1;
  return n;
}


static bool nut_awake (sim_t *sim)
{
  chip_t *chip;
  int reg;
  uint64_t val;

  chip = sim_find_chip (sim, "Nut", 0);
  if (! chip)
    return false;
  reg = sim_find_register (sim, chip, "awake");
  if (reg < 0)
    return false;
  if (! sim_read_register (sim, chip, reg, 0, & val))
    return false;
  return val != 0;
}


static bool display_enabled (sim_t *sim)
{
  calcdef_t *calcdef = sim_get_calcdef (sim);
  arch_t arch = (arch_t) calcdef_get_arch (calcdef);
  const char *chip_name;
  chip_t *chip;
  int reg;
  uint64_t val;

  if (arch == ARCH_CLASSIC)
    chip_name = "CTC/ARC";
  else if (arch == ARCH_WOODSTOCK)
    chip_name = "ACT";
  else
    return false;

  chip = sim_find_chip (sim, (char *) chip_name, 0);
  if (! chip)
    return false;
  reg = sim_find_register (sim, chip, "display_enable");
  if (reg < 0)
    return false;
  if (! sim_read_register (sim, chip, reg, 0, & val))
    return false;
  return val != 0;
}


static bool cpu_is_ready (sim_t *sim)
{
  arch_t arch = (arch_t) calcdef_get_arch (sim_get_calcdef (sim));
  if (arch == ARCH_NUT)
    return ! nut_awake (sim);
  return display_enabled (sim);
}


/* Run until op_powoff, then one more chunk so a one-instruction nap
   does not look like the idle sleep.  Wall time is only the host's
   cost of those instructions, plus the timeout if the CPU never sleeps. */
static bool run_until_sleep (sim_t *sim, int timeout_s)
{
  gint64 end = g_get_monotonic_time () + (gint64) timeout_s * 1000000;
  int asleep_streak = 0;

  while (g_get_monotonic_time () < end)
    {
      sim_run_instructions (sim, RUN_CHUNK);
      drain_display ();
      if (! nut_awake (sim))
	{
	  asleep_streak++;
	  if (asleep_streak >= 2)
	    {
	      pump_display (sim);
	      return true;
	    }
	}
      else
	asleep_streak = 0;
    }
  return false;
}


/* Classic and Woodstock CPUs never sleep; wait until display_enable is high
   and the scanned segments remain unchanged for ~200 ms of simulated time. */
static bool run_until_display_stable (sim_t *sim, int timeout_s)
{
  gint64 end = g_get_monotonic_time () + (gint64) timeout_s * 1000000;
  int chunk = insts_for_us (sim, 50000);
  segment_bitmap_t prev [MAX_DIGIT_POSITION];
  int prev_count = -1;
  int stable = 0;

  if (chunk < 64)
    chunk = 64;
  memset (prev, 0, sizeof (prev));

  while (g_get_monotonic_time () < end)
    {
      int i;
      bool same = true;

      sim_run_instructions (sim, chunk);
      pump_display (sim);
      if (! display_enabled (sim) || lcd.digit_count <= 0)
	{
	  stable = 0;
	  prev_count = -1;
	  continue;
	}
      if (lcd.digit_count != prev_count)
	same = false;
      else
	{
	  for (i = 0; i < lcd.digit_count && i < MAX_DIGIT_POSITION; i++)
	    {
	      if ((lcd.segments [i] & ~SEGMENT_ANN) !=
		  (prev [i] & ~SEGMENT_ANN))
		{
		  same = false;
		  break;
		}
	    }
	}
      if (same)
	{
	  stable++;
	  if (stable >= 4)
	    return true;
	}
      else
	{
	  stable = 0;
	  prev_count = lcd.digit_count;
	  for (i = 0; i < lcd.digit_count && i < MAX_DIGIT_POSITION; i++)
	    prev [i] = lcd.segments [i];
	}
    }
  return false;
}


static bool wait_ready (sim_t *sim, int timeout_s)
{
  arch_t arch = (arch_t) calcdef_get_arch (sim_get_calcdef (sim));
  if (arch == ARCH_NUT)
    return run_until_sleep (sim, timeout_s);
  return run_until_display_stable (sim, timeout_s);
}


/* HP-41 LCD charset for codes whose ncd text="?" would be useless. */
static const char *charset_fallback (int code)
{
  static const char *tab [128] =
    {
      [0x00] = "@",  [0x01] = "A",  [0x02] = "B",  [0x03] = "C",
      [0x04] = "D",  [0x05] = "E",  [0x06] = "F",  [0x07] = "G",
      [0x08] = "H",  [0x09] = "I",  [0x0a] = "J",  [0x0b] = "K",
      [0x0c] = "L",  [0x0d] = "M",  [0x0e] = "N",  [0x0f] = "O",
      [0x10] = "P",  [0x11] = "Q",  [0x12] = "R",  [0x13] = "S",
      [0x14] = "T",  [0x15] = "U",  [0x16] = "V",  [0x17] = "W",
      [0x18] = "X",  [0x19] = "Y",  [0x1a] = "Z",  [0x1b] = "[",
      [0x1c] = "\\", [0x1d] = "]",  [0x1e] = "^",  [0x1f] = "_",
      [0x20] = " ",  [0x21] = "!",  [0x22] = "\"", [0x23] = "#",
      [0x24] = "$",  [0x25] = "%",  [0x26] = "&",  [0x27] = "'",
      [0x28] = "(",  [0x29] = ")",  [0x2a] = "*",  [0x2b] = "+",
      [0x2c] = ",",  [0x2d] = "-",  [0x2e] = ".",  [0x2f] = "/",
      [0x30] = "0",  [0x31] = "1",  [0x32] = "2",  [0x33] = "3",
      [0x34] = "4",  [0x35] = "5",  [0x36] = "6",  [0x37] = "7",
      [0x38] = "8",  [0x39] = "9",  [0x3a] = ":",  [0x3b] = ";",
      [0x3c] = "<",  [0x3d] = "=",  [0x3e] = ">",  [0x3f] = "?",
      [0x41] = "a",  [0x42] = "b",  [0x43] = "c",  [0x44] = "d",
      [0x45] = "e",  [0x61] = "a",  [0x62] = "b",  [0x63] = "c",
      [0x64] = "d",  [0x65] = "e",  [0x66] = "f",  [0x67] = "g",
      [0x68] = "h",  [0x69] = "i",  [0x6a] = "j",  [0x6b] = "k",
      [0x6c] = "l",  [0x6d] = "m",  [0x6e] = "n",  [0x6f] = "o",
      [0x70] = "p",  [0x71] = "q",  [0x72] = "r",  [0x73] = "s",
      [0x74] = "t",  [0x75] = "u",  [0x76] = "v",  [0x77] = "w",
      [0x78] = "x",  [0x79] = "y",  [0x7a] = "z",
    };
  if (code < 0 || code > 127 || ! tab [code])
    return "?";
  return tab [code];
}


static char decode_7seg (unsigned int base)
{
  /* Bits 0..6 correspond to segments a..g (see display.h). */
  switch (base)
    {
    case 0x00: return ' ';
    case 0x3f: return '0';
    case 0x06: return '1';
    case 0x5b: return '2';
    case 0x4f: return '3';
    case 0x66: return '4';
    case 0x6d: return '5';
    case 0x7d: return '6';
    case 0x07: return '7';
    case 0x7f: return '8';
    case 0x6f: return '9';
    case 0x40: return '-';
    case 0x77: return 'A';
    case 0x7c: return 'b';
    case 0x39: return 'C';
    case 0x58: return 'c';
    case 0x5e: return 'd';
    case 0x79: return 'E';
    case 0x71: return 'F';
    case 0x76: return 'H';
    case 0x74: return 'h';
    case 0x04: return 'i';
    case 0x38: return 'L';
    case 0x54: return 'n';
    case 0x5c: return 'o';
    case 0x73: return 'P';
    case 0x50: return 'r';
    case 0x78: return 't';
    case 0x1c: return 'u';
    case 0x3e: return 'U';
    case 0x6e: return 'y';
    case 0x08: return '_';
    case 0x48: return '=';
    default:   return '?';
    }
}


static void seven_seg_to_string (char *buf, size_t buflen)
{
  size_t o = 0;
  int i;

  buf [0] = '\0';
  if (lcd.digit_count <= 0)
    return;

  for (i = 0; i < lcd.digit_count && i < MAX_DIGIT_POSITION; i++)
    {
      segment_bitmap_t segs = lcd.segments [i];
      unsigned int base = (unsigned int) (segs & 0x7f);
      bool dot = (segs & (1ULL << 7)) != 0;
      bool comma = dot && ((segs & (1ULL << 8)) != 0);

      if (o + 3 >= buflen)
	break;
      /* Classic uses a dedicated digit slot for the decimal point. */
      if (base == 0 && dot)
	{
	  buf [o++] = comma ? ',' : '.';
	  continue;
	}
      buf [o++] = decode_7seg (base);
      if (comma)
	buf [o++] = ',';
      else if (dot)
	buf [o++] = '.';
    }
  buf [o] = '\0';
}


static void coconut_lcd_to_string (sim_t *sim, char *buf, size_t buflen)
{
  const segment_bitmap_t *cg;
  size_t o = 0;
  int i;

  cg = calcdef_get_char_gen (sim_get_calcdef (sim), "coconut_lcd_0");
  buf [0] = '\0';
  if (! cg || lcd.digit_count <= 0)
    return;

  for (i = 0; i < lcd.digit_count && i < HEADLESS_LCD_DIGITS; i++)
    {
      segment_bitmap_t segs = lcd.segments [i];
      segment_bitmap_t base = segs & SEG_CHAR_MASK;
      int code = -1;
      int c;
      const char *glyph;
      size_t glen;

      for (c = 0; c < 128; c++)
	{
	  if ((cg [c] & SEG_CHAR_MASK) == base)
	    {
	      code = c;
	      break;
	    }
	}
      glyph = charset_fallback (code >= 0 ? code : 0x3f);
      glen = strlen (glyph);
      if (o + glen + 2 >= buflen)
	break;
      memcpy (buf + o, glyph, glen);
      o += glen;

      if ((segs & SEGMENTS_COMMA) == SEGMENTS_COMMA)
	buf [o++] = ',';
      else if ((segs & SEGMENTS_COLON) == SEGMENTS_COLON)
	buf [o++] = ':';
      else if (segs & SEGMENTS_PERIOD)
	buf [o++] = '.';
    }
  buf [o] = '\0';
}


static void lcd_to_string (sim_t *sim, char *buf, size_t buflen)
{
  if (calcdef_get_platform (sim_get_calcdef (sim)) == PLATFORM_COCONUT)
    coconut_lcd_to_string (sim, buf, buflen);
  else
    seven_seg_to_string (buf, buflen);
}


static bool is_blank_display (const char *s)
{
  while (*s)
    {
      if (! isspace ((unsigned char) *s))
	return false;
      s++;
    }
  return true;
}


static bool press_key (sim_t *sim, int user_keycode, int timeout_s)
{
  hw_keycode_t hw;
  chip_t *chip = NULL;
  chip_t *extra = NULL;
  int ret_line = 0;
  int extra_ret = 0;

  if (! calcdef_get_key (sim_get_calcdef (sim), user_keycode,
			 & hw, & chip, & ret_line, & extra, & extra_ret))
    {
      fprintf (stderr, "headless: no mapping for user keycode %d\n",
	       user_keycode);
      return false;
    }
  sim_key (sim, user_keycode, true);
  sim_run_instructions (sim, insts_for_us (sim, KEY_HOLD_US));
  drain_display ();
  sim_key (sim, user_keycode, false);
  return wait_ready (sim, timeout_s);
}


static bool press_step (sim_t *sim, key_step_t step, int timeout_s)
{
  if (step.shift_keycode != 0 &&
      ! press_key (sim, step.shift_keycode, timeout_s))
    return false;
  return press_key (sim, step.keycode, timeout_s);
}


static int next_free_port (sim_t *sim)
{
  int port;
  for (port = 1; port <= 4; port++)
    {
      if (! plugin_module_get_by_port (sim, port))
	return port;
    }
  return -1;
}


static bool install_mod (sim_t *sim, mod_arg_t *m)
{
  int port = m->port;
  plugin_module_t *mod;

  if (port == 0)
    {
      port = next_free_port (sim);
      if (port < 0)
	{
	  fprintf (stderr, "headless: no free port for '%s'\n", m->path);
	  return false;
	}
    }
  else if (port < 1 || port > 4)
    {
      fprintf (stderr, "headless: port %d out of range for '%s'\n",
	       port, m->path);
      return false;
    }
  else if (plugin_module_get_by_port (sim, port))
    {
      fprintf (stderr, "headless: port %d already occupied for '%s'\n",
	       port, m->path);
      return false;
    }

  mod = sim_install_module (sim, m->path, port, false);
  if (! mod)
    {
      fprintf (stderr, "headless: failed to load module '%s' on port %d\n",
	       m->path, port);
      return false;
    }
  return true;
}


/* Parse PATH or PATH:PORT. On Unix, the last ':' followed by digits is the
   port; otherwise the whole string is the path. */
static bool parse_mod_arg (const char *arg, mod_arg_t *out)
{
  const char *colon = strrchr (arg, ':');
  char *end;
  long port;

  out->port = 0;
  if (colon && colon > arg && colon [1])
    {
      port = strtol (colon + 1, & end, 10);
      if (*end == '\0' && end != colon + 1)
	{
	  out->port = (int) port;
	  out->path = newstrn ((char *) arg, (int) (colon - arg));
	  return true;
	}
    }
  out->path = newstr (arg);
  return true;
}


static int append_step (key_step_t *seq, int *n, int keycode, int shift_keycode)
{
  if (*n >= MAX_KEY_SEQ)
    {
      fprintf (stderr, "headless: --keys sequence too long\n");
      return -1;
    }
  seq [*n].keycode = keycode;
  seq [*n].shift_keycode = shift_keycode;
  (*n)++;
  return 0;
}


static int append_alpha_string (key_step_t *seq, int *n, const char *s)
{
  const unsigned char *p = (const unsigned char *) s;
  if (append_step (seq, n, 4, 0) < 0)  /* ALPHA */
    return -1;
  while (*p)
    {
      int kc = shifted_alpha_keycode (*p);
      if (kc >= 0)
	{
	  if (append_step (seq, n, kc, 31) < 0)
	    return -1;
	  p++;
	  continue;
	}
      kc = alpha_keycode (*p);
      if (kc < 0)
	{
	  fprintf (stderr, "headless: unsupported alpha character '%c'\n", *p);
	  return -1;
	}
      /* Digit keys share scancodes with Z/=/?/…; SHIFT+digit enters the
	 digit character in ALPHA (same as the faceplate). */
      if (append_step (seq, n, kc, (*p >= '0' && *p <= '9') ? 31 : 0) < 0)
	return -1;
      p++;
    }
  if (append_step (seq, n, 4, 0) < 0)  /* ALPHA */
    return -1;
  return 0;
}


/* Emit key steps for a numeric literal (optional leading '-', digits,
   at most one '.', at least one digit).  Returns 1 if appended, 0 if tok
   is not a numeric literal, or -1 on error / MAX_KEY_SEQ overflow. */
static int append_number_literal (const key_profile_t *prof,
				  key_step_t *seq, int *n, const char *tok)
{
  const char *p = tok;
  bool neg = false;
  bool seen_dot = false;
  bool seen_digit = false;

  if (*p == '-')
    {
      neg = true;
      p++;
    }
  while (*p)
    {
      if (*p >= '0' && *p <= '9')
	seen_digit = true;
      else if (*p == '.' && ! seen_dot)
	seen_dot = true;
      else
	return 0;
      p++;
    }
  if (! seen_digit)
    return 0;

  if (seen_dot && prof->dot_keycode == 0)
    {
      fprintf (stderr, "headless: %s has no decimal point key\n", prof->name);
      return -1;
    }
  if (neg && prof->chs_keycode == 0)
    {
      fprintf (stderr, "headless: %s has no CHS key\n", prof->name);
      return -1;
    }

  p = neg ? tok + 1 : tok;
  while (*p)
    {
      int kc = (*p == '.') ? prof->dot_keycode : prof->digits [*p - '0'];
      if (append_step (seq, n, kc, 0) < 0)
	return -1;
      p++;
    }
  /* Emit CHS after the digits so the calculator negates the new entry. */
  if (neg && append_step (seq, n, prof->chs_keycode, 0) < 0)
    return -1;
  return 1;
}


/* Parse a raw user keycode token k<NN> or K<NN> (optional leading '-' for
   Topcat right-hand keys). Returns 1 if parsed, 0 if not a raw keycode,
   or -1 if the keycode does not exist on calcdef. */
static int parse_raw_keycode (calcdef_t *calcdef, const char *tok, int *out_kc)
{
  const char *p = tok;
  char *end;
  long val;
  hw_keycode_t hw;
  chip_t *chip = NULL;
  chip_t *extra = NULL;
  int ret_line = 0;
  int extra_ret = 0;

  if (p [0] != 'k' && p [0] != 'K')
    return 0;
  p++;
  if (*p == '-')
    p++;
  if (! isdigit ((unsigned char) *p))
    return 0;
  val = strtol (tok + 1, & end, 10);
  if (*end != '\0')
    return 0;
  if (! calcdef_get_key (calcdef, (int) val,
			 & hw, & chip, & ret_line, & extra, & extra_ret))
    {
      fprintf (stderr, "headless: no mapping for user keycode %ld\n", val);
      return -1;
    }
  *out_kc = (int) val;
  return 1;
}


/* Expand --keys text into press steps. */
static int parse_keys (calcdef_t *calcdef,
		       const key_profile_t *prof,
		       const char *text, key_step_t *seq, int *n)
{
  const char *p = text;
  *n = 0;
  while (*p)
    {
      while (*p && isspace ((unsigned char) *p))
	p++;
      if (! *p)
	break;
      if (*p == '"')
	{
	  const char *start;
	  char *str;
	  if (! prof->has_alpha)
	    {
	      fprintf (stderr, "headless: %s does not support ALPHA strings\n",
		       prof->name);
	      return -1;
	    }
	  p++;
	  start = p;
	  while (*p && *p != '"')
	    p++;
	  if (*p != '"')
	    {
	      fprintf (stderr, "headless: unterminated string in --keys\n");
	      return -1;
	    }
	  str = newstrn ((char *) start, (int) (p - start));
	  p++;
	  if (append_alpha_string (seq, n, str) < 0)
	    {
	      free (str);
	      return -1;
	    }
	  free (str);
	  continue;
	}
      {
	const char *start = p;
	char tok [64];
	size_t len;
	const key_name_t *kn;
	while (*p && ! isspace ((unsigned char) *p) && *p != '"')
	  p++;
	len = (size_t) (p - start);
	if (len >= sizeof (tok))
	  {
	    fprintf (stderr, "headless: key token too long\n");
	    return -1;
	  }
	memcpy (tok, start, len);
	tok [len] = '\0';
	kn = lookup_key (prof, tok);
	if (! kn)
	  {
	    int raw_kc = 0;
	    int rc = parse_raw_keycode (calcdef, tok, & raw_kc);
	    if (rc < 0)
	      return -1;
	    if (rc > 0)
	      {
		if (append_step (seq, n, raw_kc, 0) < 0)
		  return -1;
		continue;
	      }
	    rc = append_number_literal (prof, seq, n, tok);
	    if (rc < 0)
	      return -1;
	    if (rc > 0)
	      continue;
	    fprintf (stderr, "headless: unknown key '%s'\n", tok);
	    return -1;
	  }
	if (append_step (seq, n, kn->user_keycode, kn->shift_keycode) < 0)
	  return -1;
      }
    }
  return 0;
}


static bool parse_switch_arg (const char *arg, switch_arg_t *out)
{
  const char *eq = strchr (arg, '=');
  char *end1, *end2;
  long num, pos;

  if (! eq || eq == arg || ! eq [1])
    return false;
  num = strtol (arg, & end1, 10);
  if (end1 != eq || num < 0)
    return false;
  pos = strtol (eq + 1, & end2, 10);
  if (*end2 != '\0' || pos < 0)
    return false;
  out->number = (int) num;
  out->pos = (int) pos;
  return true;
}


static void apply_kml_default_switches (sim_t *sim, const char *model)
{
  char *nui_fn = find_file_with_suffix ((char *) model, ".nui", default_path);
  char *kml_fn = NULL;
  kml_t *kml = NULL;
  int i;

  if (nui_fn)
    {
      GsfInfile *nui = open_zip_file (nui_fn);
      if (nui)
	{
	  kml_fn = base_filename_with_suffix (nui_fn, "kml");
	  if (kml_fn)
	    kml = read_kml_file_from_gsfinfile (nui, kml_fn);
	  close_zip_file (nui);
	}
    }
  else
    {
      kml_fn = find_file_with_suffix ((char *) model, ".kml", default_path);
      if (kml_fn)
	kml = read_kml_file (kml_fn);
    }

  if (kml)
    {
      for (i = 0; i < KML_MAX_SWITCH; i++)
	{
	  if (kml->kswitch [i])
	    sim_set_switch (sim, i, kml->kswitch [i]->default_position);
	}
      free_kml (kml);
    }

  free (kml_fn);
  free (nui_fn);
}


bool headless_requested (int argc, char **argv)
{
  int i;
  for (i = 1; i < argc; i++)
    {
      if (strcmp (argv [i], "--mod") == 0 ||
	  strcmp (argv [i], "--switch") == 0 ||
	  strcmp (argv [i], "--keys") == 0 ||
	  strcmp (argv [i], "--show") == 0 ||
	  strcmp (argv [i], "--expect") == 0 ||
	  strcmp (argv [i], "--timeout") == 0)
	return true;
    }
  return false;
}


int headless_main (int argc, char **argv)
{
  char *model = NULL;
  mod_arg_t mods [MAX_MODS];
  int nmods = 0;
  switch_arg_t switches [MAX_SWITCHES];
  int nswitches = 0;
  char *keys_text = NULL;
  char *expect_text = NULL;
  bool show = false;
  int timeout_s = DEFAULT_TIMEOUT_S;
  key_step_t seq [MAX_KEY_SEQ];
  int nseq = 0;
  char *ncd_fn;
  sim_t *sim;
  calcdef_t *calcdef;
  const key_profile_t *prof;
  int i;
  int status = 0;
  char lcd_buf [LCD_BUF];

  memset (mods, 0, sizeof (mods));

  for (i = 1; i < argc; i++)
    {
      if (strcmp (argv [i], "--mod") == 0)
	{
	  if (++i >= argc)
	    fatal (1, "--mod needs PATH or PATH:PORT\n");
	  if (nmods >= MAX_MODS)
	    fatal (1, "too many --mod arguments\n");
	  if (! parse_mod_arg (argv [i], & mods [nmods]))
	    fatal (1, "bad --mod '%s'\n", argv [i]);
	  nmods++;
	}
      else if (strcmp (argv [i], "--switch") == 0)
	{
	  if (++i >= argc)
	    fatal (1, "--switch needs N=POS\n");
	  if (nswitches >= MAX_SWITCHES)
	    fatal (1, "too many --switch arguments\n");
	  if (! parse_switch_arg (argv [i], & switches [nswitches]))
	    fatal (1, "bad --switch '%s' (expected N=POS)\n", argv [i]);
	  nswitches++;
	}
      else if (strcmp (argv [i], "--keys") == 0)
	{
	  if (++i >= argc)
	    fatal (1, "--keys needs a string\n");
	  keys_text = argv [i];
	}
      else if (strcmp (argv [i], "--show") == 0)
	show = true;
      else if (strcmp (argv [i], "--expect") == 0)
	{
	  if (++i >= argc)
	    fatal (1, "--expect needs a string\n");
	  expect_text = argv [i];
	  show = true;
	}
      else if (strcmp (argv [i], "--timeout") == 0)
	{
	  if (++i >= argc)
	    fatal (1, "--timeout needs seconds\n");
	  timeout_s = atoi (argv [i]);
	  if (timeout_s <= 0)
	    fatal (1, "--timeout must be positive\n");
	}
      else if (argv [i][0] == '-')
	fatal (1, "unrecognized headless option '%s'\n", argv [i]);
      else if (! model)
	model = argv [i];
      else
	fatal (1, "unexpected argument '%s'\n", argv [i]);
    }

  if (! model)
    fatal (1, "headless mode needs a model (e.g. 41cx, 12c, 35)\n");
  if (! keys_text && ! show && nmods == 0)
    fatal (1, "headless mode needs --mod, --keys, and/or --show\n");

  ncd_fn = find_file_with_suffix (model, ".ncd", default_path);
  if (! ncd_fn)
    fatal (2, "can't find %s.ncd\n", model);

  sim = sim_init (ncd_fn,
		  headless_display_update,
		  NULL);
  calcdef = sim_get_calcdef (sim);
  {
    arch_t arch = (arch_t) calcdef_get_arch (calcdef);
    if (arch != ARCH_NUT && arch != ARCH_CLASSIC && arch != ARCH_WOODSTOCK)
      fatal (2, "headless mode does not support this architecture\n");
  }

  prof = select_key_profile (calcdef);
  if (! prof)
    fatal (2, "headless: no key profile for %s\n", model);

  if (nmods > 0 && ! prof->has_modules)
    {
      fprintf (stderr, "headless: %s does not support --mod\n", prof->name);
      status = 2;
      goto done;
    }

  if (keys_text && parse_keys (calcdef, prof, keys_text, seq, & nseq) < 0)
    {
      status = 2;
      goto done;
    }

  for (i = 0; i < nmods; i++)
    {
      if (! install_mod (sim, & mods [i]))
	{
	  status = 2;
	  goto done;
	}
    }

  sim_reset (sim);
  apply_kml_default_switches (sim, model);
  for (i = 0; i < nswitches; i++)
    {
      if (! sim_set_switch (sim, switches [i].number, switches [i].pos))
	{
	  fprintf (stderr, "headless: invalid switch %d=%d for %s\n",
		   switches [i].number, switches [i].pos, model);
	  status = 2;
	  goto done;
	}
    }

  if (! wait_ready (sim, timeout_s))
    {
      fprintf (stderr, "headless: timeout waiting for power-on ready\n");
      status = 1;
      goto done;
    }

  /* Voyager starts with the display off after reset; press ON to wake. */
  lcd_to_string (sim, lcd_buf, sizeof (lcd_buf));
  if (calcdef_get_platform (calcdef) == PLATFORM_VOYAGER &&
      is_blank_display (lcd_buf))
    {
      if (! press_key (sim, 41, timeout_s))
	{
	  fprintf (stderr, "headless: timeout waking calculator\n");
	  status = 1;
	  goto done;
	}
      lcd_to_string (sim, lcd_buf, sizeof (lcd_buf));
    }

  /* Cold start with empty RAM shows MEMORY LOST (41C), Pr Error (Voyager),
     or Error (19C/29C) until a key clears it. */
  if (prof->clear_error_keycode != 0 &&
      (strstr (lcd_buf, "MEMORY LOST") != NULL ||
       strstr (lcd_buf, "Error") != NULL))
    {
      int tries;
      for (tries = 0; tries < 5; tries++)
	{
	  if (! press_key (sim, prof->clear_error_keycode, timeout_s))
	    {
	      fprintf (stderr,
		       "headless: timeout after clearing cold-start error\n");
	      status = 1;
	      goto done;
	    }
	  lcd_to_string (sim, lcd_buf, sizeof (lcd_buf));
	  if (getenv ("HEADLESS_TRACE"))
	    fprintf (stderr, "headless: clear try %d lcd='%s'\n",
		     tries, lcd_buf);
	  if (strstr (lcd_buf, "MEMORY LOST") == NULL &&
	      strstr (lcd_buf, "Error") == NULL)
	    break;
	}
      if (strstr (lcd_buf, "MEMORY LOST") != NULL ||
	  strstr (lcd_buf, "Error") != NULL)
	{
	  fprintf (stderr, "headless: cold-start error uncleared (lcd='%s')\n",
		   lcd_buf);
	  status = 1;
	  goto done;
	}
    }

  for (i = 0; i < nseq; i++)
    {
      if (! press_step (sim, seq [i], timeout_s))
	{
	  fprintf (stderr, "headless: timeout waiting for ready after keys\n");
	  status = 1;
	  goto done;
	}
      if (getenv ("HEADLESS_TRACE"))
	{
	  lcd_to_string (sim, lcd_buf, sizeof (lcd_buf));
	  fprintf (stderr, "headless: after key %d (shift %d) lcd='%s' ready=%d\n",
		   seq [i].keycode, seq [i].shift_keycode,
		   lcd_buf, cpu_is_ready (sim) ? 1 : 0);
	}
    }

  if ((nseq > 0 || show || expect_text) && ! cpu_is_ready (sim))
    {
      if (! wait_ready (sim, timeout_s))
	{
	  fprintf (stderr, "headless: timeout waiting for ready after keys\n");
	  status = 1;
	  goto done;
	}
    }

  pump_display (sim);
  lcd_to_string (sim, lcd_buf, sizeof (lcd_buf));

  if (show)
    printf ("%s\n", lcd_buf);

  if (expect_text)
    {
      /* Compare with whitespace normalized: trim ends. */
      char *got = g_strstrip (g_strdup (lcd_buf));
      char *want = g_strstrip (g_strdup (expect_text));
      if (strcmp (got, want) != 0)
	{
	  fprintf (stderr, "headless: expect failed: got %s want %s\n",
		   got, want);
	  status = 1;
	}
      g_free (got);
      g_free (want);
    }

 done:
  sim_quit (sim);
  for (i = 0; i < nmods; i++)
    free (mods [i].path);
  free (ncd_fn);
  return status;
}
