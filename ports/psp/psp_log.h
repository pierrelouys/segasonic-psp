/* Name:        psp_log.h
 * Description: the PSP frontend's log switch. S32_LOGGING is 1 in the debug target (PSPLink: segasonic.log, the
 *              frame report) and 0 in the release one, where S32_LOG(...) is nothing at all: its arguments are not
 *              evaluated, the log file is not opened and the frame report and its profile hooks are not compiled.
 */
#ifndef S32_PSP_LOG_H
#define S32_PSP_LOG_H

#include <stdio.h>

#ifndef S32_LOGGING
#define S32_LOGGING 1
#endif

#if S32_LOGGING
#define S32_LOG(...) fprintf(stderr, __VA_ARGS__)
#else
#define S32_LOG(...) ((void)0)
#endif

#endif
