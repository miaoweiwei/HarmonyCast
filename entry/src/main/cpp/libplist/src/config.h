/* Hand-written config.h for the vendored libplist build.
 *
 * Upstream generates this from autoconf, which we do not run on HarmonyOS.
 * HarmonyOS is musl based, so the libc provides memmem, strndup and strptime.
 * Only the macros libplist actually references are defined here. */
#ifndef LIBPLIST_CONFIG_H
#define LIBPLIST_CONFIG_H

#define PACKAGE_VERSION "2.3.0"
#define PACKAGE_STRING "libplist 2.3.0"
#define PACKAGE_BUGREPORT "https://github.com/libimobiledevice/libplist/issues"

#define HAVE_MEMMEM 1
#define HAVE_STRNDUP 1
#define HAVE_STRPTIME 1

#endif /* LIBPLIST_CONFIG_H */
