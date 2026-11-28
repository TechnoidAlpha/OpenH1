/*
XGPU_GALAXY.H

The guest-to-Vulkan description of the menu galaxy.  This is deliberately
plain, fixed-width guest memory: the host never follows a native pointer.
*/

#ifndef __HALO_LINUX_XGPU_GALAXY_H
#define __HALO_LINUX_XGPU_GALAXY_H

#include <stddef.h>
#include <stdint.h>

#define XGPU_GALAXY_MAGIC 0x584c4147u /* GALX, little endian */
#define XGPU_GALAXY_VERSION 1u
/* the image format (xgpu_images.h's XGPU_IMAGE_GALAXY), here for the host,
which has no xgpu_images.h */
#define XGPU_GALAXY_IMAGE_FORMAT 1u

enum
{
	XGPU_GALAXY_LIVE = 1,
	XGPU_GALAXY_STORED = 2,
	XGPU_GALAXY_AUTO = 3,
};

struct xgpu_galaxy_block
{
	uint32_t magic, version;
	uint32_t instance_count;
	/* guest address, count rows of eight IEEE half floats */
	uint32_t instance_data;
	uint32_t instance_serial;
	uint32_t mode;
	uint32_t frame;
	uint32_t reserved;
	float cam0[4], cam1[4], fit[4], sig[4];
	/* exposure, knee, unused, unused */
	float tone[4];
};

_Static_assert(sizeof(struct xgpu_galaxy_block) == 112, "xgpu galaxy block");
_Static_assert(offsetof(struct xgpu_galaxy_block, instance_data) == 12, "xgpu galaxy rows");
_Static_assert(offsetof(struct xgpu_galaxy_block, cam0) == 32, "xgpu galaxy cam0");
_Static_assert(offsetof(struct xgpu_galaxy_block, tone) == 96, "xgpu galaxy tone");

#endif
