/*
 * version.h - shared program information for the Lone Wolfe Unix tools
 * for Windows (tail, more, less).
 *
 * This header is included by both the C++ sources and the resource
 * scripts, so it may only contain #define lines.
 *
 * (C)opyright 2026 by Robert Wolfe & Lone Wolfe Software.
 */
#ifndef LW_VERSION_H
#define LW_VERSION_H

#define LW_COMPANY      "Lone Wolfe Software"
#define LW_AUTHOR       "Robert Wolfe"
#define LW_EMAIL        "rwolfe@twc.com"
#define LW_BBS          "http://brinkbbs.org"
#define LW_COPYRIGHT    "(C)opyright 2026 by Robert Wolfe & Lone Wolfe Software."
#define LW_WRITTEN_BY   "Program Written by Robert Wolfe <rwolfe@twc.com>"
#define LW_SUPPORT      "Support BBS - <http://brinkbbs.org>"
#define LW_SUITE        "Lone Wolfe Unix Tools for Windows"

/* build_info.h is generated at build time (see Makefile / CMakeLists.txt).
 * It defines LW_VERSION_STR, LW_VER_MAJOR/MINOR/PATCH, LW_BUILD_NUM,
 * LW_FILEVER_STR, LW_BUILD_DATE, LW_BUILD_TIME and LW_BUILD_STAMP. */
#include "build_info.h"

#endif
