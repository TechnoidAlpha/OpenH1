/* Local MCC packages retain their virtual identity in either disk layout. */
#ifndef MCC_LOCAL_PACKAGE_H
#define MCC_LOCAL_PACKAGE_H

/* Resolve only nested local map/resource files. Direct package files win;
 * returning zero leaves the established translation and missing-file path.
 * mcc_maps_root is the mcc_maps folder itself (the data root's, or
 * paths.mcc_maps: xbox_files.c's mcc_maps_folder). */
int mcc_local_package_path(const char *request, const char *mcc_maps_root, char *path, unsigned long size);

#endif
