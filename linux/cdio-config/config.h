/* config.h for the bundled libcdio and syslinux sources, Linux build */
#ifndef RUFUS_LINUX_CONFIG_H
#define RUFUS_LINUX_CONFIG_H

#define EMPTY_ARRAY_SIZE
#define DO_NOT_WANT_COMPATIBILITY
#define LIBCDIO_CONFIG_H 1
#define STDC_HEADERS 1

#define HAVE_ERRNO_H 1
#define HAVE_FCNTL_H 1
#define HAVE_INTTYPES_H 1
#define HAVE_LIMITS_H 1
#define HAVE_STDARG_H 1
#define HAVE_STDBOOL_H 1
#define HAVE_STDINT_H 1
#define HAVE_STDIO_H 1
#define HAVE_STDLIB_H 1
#define HAVE_STRING_H 1
#define HAVE_STRINGS_H 1
#define HAVE_SYS_STAT_H 1
#define HAVE_SYS_TIME_H 1
#define HAVE_SYS_TYPES_H 1
#define HAVE_UNISTD_H 1

#define HAVE_CHDIR 1
#define HAVE_FSEEKO 1
#define HAVE_FSEEKO64 1
#define HAVE_FTRUNCATE 1
#define HAVE_LSEEK64 1
#define HAVE_MEMCPY 1
#define HAVE_MEMSET 1
#define HAVE_SETENV 1
#define HAVE_UNSETENV 1
#define HAVE_SNPRINTF 1
#define HAVE_VSNPRINTF 1
#define HAVE_STRDUP 1
#define HAVE_STRNDUP 1
#define HAVE_STRTOK_R 1
#define HAVE_ICONV 1
#define ICONV_CONST
#define HAVE_TIMEGM 1
#define HAVE_GMTIME_R 1
#define HAVE_LOCALTIME_R 1
#define HAVE_STRUCT_TIMESPEC 1
#define HAVE_S_ISLNK 1
#define HAVE_S_ISSOCK 1
#define HAVE_DAYLIGHT 1
#define HAVE_TIMEZONE_VAR 1
#define HAVE_TM_GMTOFF 1
#define HAVE_TZNAME 1
#define HAVE_TZSET 1

#define HAVE_JOLIET 1
#define HAVE_ROCK 1

#endif
