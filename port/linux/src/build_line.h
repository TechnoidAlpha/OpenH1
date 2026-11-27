/*
BUILD_LINE.H

The one-line build and host description copied from Settings.
*/

#ifndef BUILD_LINE_H
#define BUILD_LINE_H

/* the maximum release text retained from the host's uname result */
#define BUILD_LINE_RELEASE_MOST 32

int build_line_os(char const *platform, char const *sysname, char const *release, char *out, unsigned long size);
int build_line_about(char const *build, char const *os, char const *gpu, char const *processor, char *out, unsigned long size);
int build_line_version_os(char const *build, char const *os, char *out, unsigned long size);

#endif
