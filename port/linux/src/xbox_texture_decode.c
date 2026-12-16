/*
XBOX_TEXTURE_DECODE.C

The Xbox's textures as they lie in its memory, read: their formats, their
layout (levels, cube faces, pitch) and their texels converted to 32-bit
BGRA, swizzled ones unswizzled. Shared by the hosts' texture caches
(port/linux/vulkan/xgpu_vulkan_textures.c, port/macos/xgpu_metal_textures.c),
which build this file beside a stand-in for the platform header. Refer to
xbox_textures.c for what an Xbox texture is.
*/

#include "xgpu.h"
#include "xgpu_coverage.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* ---------- formats */

enum texel_kind
{
	_texel_unknown,
	_texel_a8r8g8b8, _texel_x8r8g8b8, _texel_r5g6b5, _texel_a1r5g5b5, _texel_x1r5g5b5, _texel_a4r4g4b4,
	_texel_l8, _texel_al8, _texel_a8, _texel_a8l8, _texel_p8, _texel_g8b8, _texel_r8b8, _texel_r6g5b5,
	_texel_l16, _texel_v16u16, _texel_a8b8g8r8, _texel_b8g8r8a8, _texel_r8g8b8a8, _texel_r5g5b5a1,
	_texel_r4g4b4a4, _texel_yuy2, _texel_uyvy, _texel_d24s8, _texel_d16,
	_texel_dxt1, _texel_dxt3, _texel_dxt5,
};

struct format_information
{
	unsigned char kind;
	unsigned char bytes; /* per texel; per 4x4 block for DXT */
	unsigned char linear;
};

static struct format_information format_information(DWORD format)
{
	static const struct format_information table[0x42] =
	{
		[0x00] = { _texel_l8, 1, 0 },
		[0x01] = { _texel_al8, 1, 0 },
		[0x02] = { _texel_a1r5g5b5, 2, 0 },
		[0x03] = { _texel_x1r5g5b5, 2, 0 },
		[0x04] = { _texel_a4r4g4b4, 2, 0 },
		[0x05] = { _texel_r5g6b5, 2, 0 },
		[0x06] = { _texel_a8r8g8b8, 4, 0 },
		[0x07] = { _texel_x8r8g8b8, 4, 0 },
		[0x0b] = { _texel_p8, 1, 0 },
		[0x0c] = { _texel_dxt1, 8, 0 },
		[0x0e] = { _texel_dxt3, 16, 0 },
		[0x0f] = { _texel_dxt5, 16, 0 },
		[0x10] = { _texel_a1r5g5b5, 2, 1 },
		[0x11] = { _texel_r5g6b5, 2, 1 },
		[0x12] = { _texel_a8r8g8b8, 4, 1 },
		[0x13] = { _texel_l8, 1, 1 },
		[0x16] = { _texel_r8b8, 2, 1 },
		[0x17] = { _texel_g8b8, 2, 1 },
		[0x19] = { _texel_a8, 1, 0 },
		[0x1a] = { _texel_a8l8, 2, 0 },
		[0x1b] = { _texel_al8, 1, 1 },
		[0x1c] = { _texel_x1r5g5b5, 2, 1 },
		[0x1d] = { _texel_a4r4g4b4, 2, 1 },
		[0x1e] = { _texel_x8r8g8b8, 4, 1 },
		[0x1f] = { _texel_a8, 1, 1 },
		[0x20] = { _texel_a8l8, 2, 1 },
		[0x24] = { _texel_yuy2, 2, 1 },
		[0x25] = { _texel_uyvy, 2, 1 },
		[0x27] = { _texel_r6g5b5, 2, 0 },
		[0x28] = { _texel_g8b8, 2, 0 },
		[0x29] = { _texel_r8b8, 2, 0 },
		[0x2a] = { _texel_d24s8, 4, 0 },
		[0x2b] = { _texel_d24s8, 4, 0 },
		[0x2c] = { _texel_d16, 2, 0 },
		[0x2d] = { _texel_d16, 2, 0 },
		[0x2e] = { _texel_d24s8, 4, 1 },
		[0x2f] = { _texel_d24s8, 4, 1 },
		[0x30] = { _texel_d16, 2, 1 },
		[0x31] = { _texel_d16, 2, 1 },
		[0x32] = { _texel_l16, 2, 0 },
		[0x33] = { _texel_v16u16, 4, 0 },
		[0x35] = { _texel_l16, 2, 1 },
		[0x36] = { _texel_v16u16, 4, 1 },
		[0x37] = { _texel_r6g5b5, 2, 1 },
		[0x38] = { _texel_r5g5b5a1, 2, 0 },
		[0x39] = { _texel_r4g4b4a4, 2, 0 },
		[0x3a] = { _texel_a8b8g8r8, 4, 0 },
		[0x3b] = { _texel_b8g8r8a8, 4, 0 },
		[0x3c] = { _texel_r8g8b8a8, 4, 0 },
		[0x3d] = { _texel_r5g5b5a1, 2, 1 },
		[0x3e] = { _texel_r4g4b4a4, 2, 1 },
		[0x3f] = { _texel_a8b8g8r8, 4, 1 },
		[0x40] = { _texel_b8g8r8a8, 4, 1 },
		[0x41] = { _texel_r8g8b8a8, 4, 1 },
	};
	struct format_information unknown = { _texel_a8r8g8b8, 4, 0 };

	if (format < sizeof(table) / sizeof(table[0]) && table[format].kind != _texel_unknown)
		return table[format];
	return unknown;
}

static BOOL kind_compressed(unsigned char kind)
{
	return kind == _texel_dxt1 || kind == _texel_dxt3 || kind == _texel_dxt5;
}

/* ---------- geometry of a texture in memory */

static unsigned long floor_log2(unsigned long value)
{
	unsigned long result = 0;

	while (value > 1)
	{
		value >>= 1;
		result++;
	}
	return result;
}

unsigned long xgpu_texture_level_dimension(unsigned long base, unsigned long level)
{
	unsigned long value = base >> level;

	return value ? value : 1;
}

void xgpu_texture_describe(DWORD format_word, DWORD size_word, struct xgpu_texture_description *description)
{
	struct format_information information;

	memset(description, 0, sizeof(*description));
	description->format = (format_word & D3DFORMAT_FORMAT_MASK) >> D3DFORMAT_FORMAT_SHIFT;
	information = format_information(description->format);
	description->cube_map = (format_word & D3DFORMAT_CUBEMAP) != 0;
	description->compressed = kind_compressed(information.kind);
	if (size_word && description->compressed)
	{
		/* a compressed texture of sides only Halo PC draws (an Xbox has no
		linear DXT format, so this is never a linear texture's Size word):
		its true sides, its levels as the Format word says, a volume's depth
		less one where the power-of-two sides would be, and its blocks
		unswizzled one level after another, as any DXT texture's
		(xbox_texture_cache.c, texture_cache_initialize_hardware_format) */
		description->width = (size_word & D3DSIZE_WIDTH_MASK) + 1;
		description->height = ((size_word & D3DSIZE_HEIGHT_MASK) >> D3DSIZE_HEIGHT_SHIFT) + 1;
		description->depth = ((format_word >> D3DFORMAT_USIZE_SHIFT) & 0xfff) + 1;
		description->levels = (format_word & D3DFORMAT_MIPMAP_MASK) >> D3DFORMAT_MIPMAP_SHIFT;
		if (!description->levels)
			description->levels = 1;
		description->linear = FALSE;
		description->pitch = ((description->width + 3) / 4) * information.bytes;
	}
	else if (size_word)
	{
		description->width = (size_word & D3DSIZE_WIDTH_MASK) + 1;
		description->height = ((size_word & D3DSIZE_HEIGHT_MASK) >> D3DSIZE_HEIGHT_SHIFT) + 1;
		description->depth = 1;
		description->levels = 1;
		description->pitch = (((size_word & D3DSIZE_PITCH_MASK) >> D3DSIZE_PITCH_SHIFT) + 1) * D3DTEXTURE_PITCH_ALIGNMENT;
		description->linear = TRUE;
	}
	else
	{
		description->width = 1UL << ((format_word & D3DFORMAT_USIZE_MASK) >> D3DFORMAT_USIZE_SHIFT);
		description->height = 1UL << ((format_word & D3DFORMAT_VSIZE_MASK) >> D3DFORMAT_VSIZE_SHIFT);
		description->depth = 1UL << ((format_word & D3DFORMAT_PSIZE_MASK) >> D3DFORMAT_PSIZE_SHIFT);
		description->levels = (format_word & D3DFORMAT_MIPMAP_MASK) >> D3DFORMAT_MIPMAP_SHIFT;
		if (!description->levels)
			description->levels = 1;
		description->linear = information.linear;
		description->pitch = description->width * information.bytes;
	}
	if ((format_word & D3DFORMAT_DIMENSION_MASK) >> D3DFORMAT_DIMENSION_SHIFT != 3)
		description->depth = 1;
}

unsigned long xgpu_texture_level_size(const struct xgpu_texture_description *description, unsigned long level)
{
	struct format_information information = format_information(description->format);
	unsigned long width = xgpu_texture_level_dimension(description->width, level);
	unsigned long height = xgpu_texture_level_dimension(description->height, level);
	unsigned long depth = xgpu_texture_level_dimension(description->depth, level);

	if (description->compressed)
		return ((width + 3) / 4) * ((height + 3) / 4) * information.bytes * depth;
	if (description->linear)
		return description->pitch * height;
	return width * height * depth * information.bytes;
}

unsigned long xgpu_texture_level_offset(const struct xgpu_texture_description *description, unsigned long level)
{
	unsigned long offset = 0;
	unsigned long index;

	for (index = 0; index < level && index < description->levels; index++)
		offset += xgpu_texture_level_size(description, index);
	return offset;
}

unsigned long xgpu_texture_face_size(const struct xgpu_texture_description *description)
{
	unsigned long size = xgpu_texture_level_offset(description, description->levels);

	if (description->cube_map)
		size = (size + D3DTEXTURE_CUBEFACE_ALIGNMENT - 1) & ~(unsigned long)(D3DTEXTURE_CUBEFACE_ALIGNMENT - 1);
	return size;
}

unsigned long xgpu_texture_texels_describe(DWORD format, unsigned long width, unsigned long height,
	unsigned long pitch, unsigned long levels, unsigned long bytes, struct xgpu_texture_description *description)
{
	struct format_information information = format_information(format);
	unsigned long level;

	memset(description, 0, sizeof(*description));
	if (information.kind == _texel_p8 || !width || !height || width > 16384 || height > 16384)
		return 0;
	description->format = format;
	description->width = width;
	description->height = height;
	description->depth = 1;
	description->compressed = kind_compressed(information.kind);
	description->linear = information.linear;
	description->pitch = description->linear ? pitch : description->compressed ?
		((width + 3) / 4) * information.bytes : width * information.bytes;
	if (description->linear && pitch < width * information.bytes)
		return 0;
	description->levels = description->linear || !levels ? 1 : levels < 15 ? levels : 15;
	if (xgpu_texture_level_size(description, 0) > bytes)
		return 0;
	/* (the levels whose texels are all there: the first always) */
	for (level = 1; level < description->levels; level++)
	{
		if (xgpu_texture_level_offset(description, level) + xgpu_texture_level_size(description, level) > bytes)
			break;
	}
	description->levels = level;
	return level;
}

BOOL xgpu_texture_decode_rgba(const struct xgpu_texture_description *description, unsigned long level,
	const unsigned char *texels, DWORD *destination)
{
	const unsigned char *source = texels + xgpu_texture_level_offset(description, level);
	unsigned long count = xgpu_texture_level_dimension(description->width, level) *
		xgpu_texture_level_dimension(description->height, level), index;

	if (description->compressed)
		xgpu_texture_decode_dxt(description, level, source, destination);
	else if (!xgpu_texture_decode_level(description, level, source, NULL, destination))
		return FALSE;
	/* (ARGB words, BGRA bytes, to RGBA) */
	for (index = 0; index < count; index++)
	{
		DWORD value = destination[index];

		destination[index] = (value & 0xff00ff00UL) | ((value >> 16) & 0xffUL) | ((value & 0xffUL) << 16);
	}
	return TRUE;
}

int xgpu_texture_minimum_alpha(const struct xgpu_texture_description *description, const unsigned char *texels)
{
	struct format_information information = format_information(description->format);
	unsigned long level, least = 255;

	switch (information.kind)
	{
	case _texel_x8r8g8b8:
	case _texel_r5g6b5:
	case _texel_x1r5g5b5:
		return 255;
	case _texel_dxt1:
	case _texel_dxt3:
	case _texel_dxt5:
	case _texel_a8r8g8b8:
		break;
	default:
		return -1;
	}
	if (!texels || description->cube_map || description->depth > 1)
		return -1;
	for (level = 0; level < description->levels && least; level++)
	{
		const unsigned char *data = texels + xgpu_texture_level_offset(description, level);
		unsigned long size = xgpu_texture_level_size(description, level), offset;

		if (information.kind == _texel_a8r8g8b8)
		{
			/* (a linear texture's rows' padding is read with them: no more than
			the least) */
			for (offset = 3; offset < size; offset += 4)
			{
				if (data[offset] < least)
					least = data[offset];
			}
		}
		else if (information.kind == _texel_dxt1)
		{
			for (offset = 0; offset + 8 <= size; offset += 8)
			{
				const unsigned char *block = data + offset;
				unsigned long c0 = block[0] | (unsigned long)block[1] << 8, c1 = block[2] | (unsigned long)block[3] << 8;
				unsigned long indices = block[4] | (unsigned long)block[5] << 8 | (unsigned long)block[6] << 16 |
					(unsigned long)block[7] << 24;

				/* (three colours and transparent: a texel whose index is 3) */
				if (c0 <= c1 && (indices & (indices >> 1) & 0x55555555UL))
					return 0;
			}
		}
		else if (information.kind == _texel_dxt3)
		{
			/* (a block's first eight bytes: its texels' alphas, four bits each) */
			for (offset = 0; offset + 16 <= size; offset += 16)
			{
				int byte;

				for (byte = 0; byte < 8; byte++)
				{
					unsigned long low = data[offset + byte] & 0x0f, high = data[offset + byte] >> 4;

					if (low * 17 < least)
						least = low * 17;
					if (high * 17 < least)
						least = high * 17;
				}
			}
		}
		else
		{
			/* (a block's two alphas, then its texels' indices, three bits each:
			eight alphas from the first down to the second; or, the first not
			the greater, six from it up to the second, then 0 and 255) */
			for (offset = 0; offset + 16 <= size; offset += 16)
			{
				const unsigned char *block = data + offset;
				unsigned long a0 = block[0], a1 = block[1], lower = a0 > a1 ? a1 : a0;

				if (a0 <= a1)
				{
					unsigned long long indices = 0;
					int texel;

					for (texel = 0; texel < 6; texel++)
						indices |= (unsigned long long)block[2 + texel] << (8 * texel);
					for (texel = 0; texel < 16; texel++)
					{
						if (((indices >> (3 * texel)) & 7) == 6)
							return 0;
					}
				}
				if (lower < least)
					least = lower;
			}
		}
	}
	return (int)least;
}

/* whether the size is one D3DDevice_GetDeviceCaps allows (d3d8_device.c): up
to 4096 by 4096, and 512 each way for a volume */
BOOL xgpu_texture_size_supported(const struct xgpu_texture_description *description)
{
	if (description->depth > 1)
		return description->width <= 512 && description->height <= 512 && description->depth <= 512;
	return description->width <= 4096 && description->height <= 4096;
}

unsigned long xgpu_texture_level_pitch(const struct xgpu_texture_description *description, unsigned long level)
{
	struct format_information information = format_information(description->format);

	if (description->linear)
		return description->pitch;
	if (description->compressed)
		return ((xgpu_texture_level_dimension(description->width, level) + 3) / 4) * information.bytes;
	return xgpu_texture_level_dimension(description->width, level) * information.bytes;
}

/* ---------- swizzling */

struct swizzle_masks
{
	unsigned long x, y, z;
};

static struct swizzle_masks swizzle_masks(unsigned long width, unsigned long height, unsigned long depth)
{
	struct swizzle_masks masks = { 0, 0, 0 };
	unsigned long bit = 1, mask_bit = 1;
	BOOL done;

	/* bits of x, y and z alternate until each dimension runs out */
	do
	{
		done = TRUE;
		if (bit < width)
		{
			masks.x |= mask_bit;
			mask_bit <<= 1;
			done = FALSE;
		}
		if (bit < height)
		{
			masks.y |= mask_bit;
			mask_bit <<= 1;
			done = FALSE;
		}
		if (bit < depth)
		{
			masks.z |= mask_bit;
			mask_bit <<= 1;
			done = FALSE;
		}
		bit <<= 1;
	} while (!done);
	return masks;
}

static unsigned long spread(unsigned long mask, unsigned long value)
{
	unsigned long result = 0, bit = 1;

	while (value && bit)
	{
		if (mask & bit)
		{
			if (value & 1)
				result |= bit;
			value >>= 1;
		}
		bit <<= 1;
	}
	return result;
}

/* ---------- texel conversion */

static unsigned long expand5(unsigned long v) { return (v << 3) | (v >> 2); }
static unsigned long expand6(unsigned long v) { return (v << 2) | (v >> 4); }
static unsigned long expand4(unsigned long v) { return v * 0x11; }

static unsigned long argb(unsigned long a, unsigned long r, unsigned long g, unsigned long b)
{
	return (a << 24) | (r << 16) | (g << 8) | b;
}

static unsigned char clamp_byte(long value)
{
	return (unsigned char)(value < 0 ? 0 : value > 255 ? 255 : value);
}

static unsigned long yuv_to_argb(long y, long u, long v)
{
	long c = y - 16, d = u - 128, e = v - 128;

	return argb(255, clamp_byte((298 * c + 409 * e + 128) >> 8),
		clamp_byte((298 * c - 100 * d - 208 * e + 128) >> 8),
		clamp_byte((298 * c + 516 * d + 128) >> 8));
}

/* a texel's 16 and 32 bits, read only for the kinds that have them (the last
texel of a 1-byte texture read 3 bytes past it) */
#define TEXEL16(source) ((unsigned long)(source)[0] | ((unsigned long)(source)[1] << 8))
#define TEXEL32(source) (TEXEL16(source) | ((unsigned long)(source)[2] << 16) | ((unsigned long)(source)[3] << 24))

static unsigned long convert_texel(unsigned char kind, const unsigned char *source, const D3DCOLOR *palette,
	unsigned long x, const unsigned char *row)
{
	switch (kind)
	{
	case _texel_a8r8g8b8: return TEXEL32(source);
	case _texel_x8r8g8b8: return TEXEL32(source) | 0xff000000UL;
	case _texel_r5g6b5: return argb(255, expand5(TEXEL16(source) >> 11), expand6((TEXEL16(source) >> 5) & 0x3f), expand5(TEXEL16(source) & 0x1f));
	case _texel_a1r5g5b5: return argb((TEXEL16(source) & 0x8000) ? 255 : 0, expand5((TEXEL16(source) >> 10) & 0x1f), expand5((TEXEL16(source) >> 5) & 0x1f), expand5(TEXEL16(source) & 0x1f));
	case _texel_x1r5g5b5: return argb(255, expand5((TEXEL16(source) >> 10) & 0x1f), expand5((TEXEL16(source) >> 5) & 0x1f), expand5(TEXEL16(source) & 0x1f));
	case _texel_a4r4g4b4: return argb(expand4(TEXEL16(source) >> 12), expand4((TEXEL16(source) >> 8) & 0xf), expand4((TEXEL16(source) >> 4) & 0xf), expand4(TEXEL16(source) & 0xf));
	case _texel_l8: return argb(255, source[0], source[0], source[0]);
	case _texel_al8: return argb(source[0], source[0], source[0], source[0]);
	case _texel_a8: return argb(source[0], 255, 255, 255);
	case _texel_a8l8: return argb(source[1], source[0], source[0], source[0]);
	case _texel_p8: return palette ? palette[source[0]] : argb(255, source[0], source[0], source[0]);
	/* V8U8 shares this format: U (the low byte) reads as red, V as green */
	case _texel_g8b8: return argb(255, source[0], source[1], 0);
	case _texel_r8b8: return argb(255, source[1], 0, source[0]);
	case _texel_r6g5b5: return argb(255, expand6(TEXEL16(source) >> 10), expand5((TEXEL16(source) >> 5) & 0x1f), expand5(TEXEL16(source) & 0x1f));
	case _texel_l16: return argb(255, source[1], source[1], source[1]);
	case _texel_v16u16: return argb(255, source[1], source[3], 0);
	case _texel_a8b8g8r8: return argb(source[3], source[0], source[1], source[2]);
	case _texel_b8g8r8a8: return argb(source[0], source[1], source[2], source[3]);
	case _texel_r8g8b8a8: return argb(source[0], source[3], source[2], source[1]);
	case _texel_r5g5b5a1: return argb((TEXEL16(source) & 1) ? 255 : 0, expand5(TEXEL16(source) >> 11), expand5((TEXEL16(source) >> 6) & 0x1f), expand5((TEXEL16(source) >> 1) & 0x1f));
	case _texel_r4g4b4a4: return argb(expand4(TEXEL16(source) & 0xf), expand4(TEXEL16(source) >> 12), expand4((TEXEL16(source) >> 8) & 0xf), expand4((TEXEL16(source) >> 4) & 0xf));
	case _texel_yuy2:
	{
		const unsigned char *pair = row + (x & ~1UL) * 2;

		return yuv_to_argb(pair[(x & 1) ? 2 : 0], pair[1], pair[3]);
	}
	case _texel_uyvy:
	{
		const unsigned char *pair = row + (x & ~1UL) * 2;

		return yuv_to_argb(pair[(x & 1) ? 3 : 1], pair[0], pair[2]);
	}
	case _texel_d24s8: return argb(255, source[3], source[3], source[3]);
	case _texel_d16: return argb(255, source[1], source[1], source[1]);
	default: return TEXEL32(source);
	}
}

BOOL xgpu_texture_decode_level_rows(const struct xgpu_texture_description *description, unsigned long level,
	const unsigned char *source, const D3DCOLOR *palette, DWORD *destination, unsigned long y0, unsigned long y1)
{
	struct format_information information = format_information(description->format);
	unsigned long width = xgpu_texture_level_dimension(description->width, level);
	unsigned long height = xgpu_texture_level_dimension(description->height, level);
	unsigned long depth = xgpu_texture_level_dimension(description->depth, level);
	unsigned long x, y, z;

	if (y1 > height)
		y1 = height;
	if (y0 >= y1)
		return TRUE;
	if (description->linear)
	{
		/* only the texels a row's pitch holds: a Size word whose pitch is
		narrower than its width (a map's bitmap) read past the texture's
		pitch * height bytes; the rest of such a row is black (a YUV texel
		reads its pair's four bytes) */
		unsigned long row_texels = information.bytes ? description->pitch / information.bytes : 0;

		if (information.kind == _texel_yuy2 || information.kind == _texel_uyvy)
			row_texels &= ~1UL;
		for (y = y0; y < y1; y++)
		{
			const unsigned char *row = source + y * description->pitch;

			for (x = 0; x < width; x++)
				destination[y * width + x] = x < row_texels ?
					convert_texel(information.kind, row + x * information.bytes, palette, x, row) : 0;
		}
		return TRUE;
	}
	{
		struct swizzle_masks masks = swizzle_masks(width, height, depth);
		unsigned long stack_x_offsets[512];
		unsigned long *x_offsets = width <= 512 ? stack_x_offsets : malloc(width * sizeof(unsigned long));

		if (!x_offsets)
			return FALSE;
		for (x = 0; x < width; x++)
			x_offsets[x] = spread(masks.x, x);
		for (z = 0; z < depth; z++)
		{
			unsigned long z_offset = spread(masks.z, z);

			for (y = y0; y < y1; y++)
			{
				unsigned long y_offset = spread(masks.y, y) | z_offset;

				for (x = 0; x < width; x++)
				{
					const unsigned char *texel = source + (x_offsets[x] | y_offset) * information.bytes;

					destination[(z * height + y) * width + x] = convert_texel(information.kind, texel, palette, x, texel);
				}
			}
		}
		if (x_offsets != stack_x_offsets)
			free(x_offsets);
	}
	return TRUE;
}

BOOL xgpu_texture_decode_level(const struct xgpu_texture_description *description, unsigned long level,
	const unsigned char *source, const D3DCOLOR *palette, DWORD *destination)
{
	unsigned long height = xgpu_texture_level_dimension(description->height, level);

	return xgpu_texture_decode_level_rows(description, level, source, palette, destination, 0, height);
}

/* ---------- DXT decoding, for ES drivers without S3TC (Mali) */

static unsigned long color565(unsigned long value)
{
	return argb(255, expand5(value >> 11), expand6((value >> 5) & 0x3f), expand5(value & 0x1f));
}

static unsigned long mix(unsigned long a, unsigned long b, unsigned long weight_a, unsigned long weight_b,
	unsigned long divisor)
{
	unsigned long result = 0;
	int shift;

	for (shift = 0; shift < 24; shift += 8)
	{
		unsigned long channel = (((a >> shift) & 0xff) * weight_a + ((b >> shift) & 0xff) * weight_b) / divisor;

		result |= channel << shift;
	}
	return result | 0xff000000UL;
}

/* one 4x4 block's colors; dxt1 selects the punch-through alpha mode */
static void dxt_color_block(const unsigned char *block, BOOL dxt1, unsigned long colors[16])
{
	unsigned long c0 = block[0] | (block[1] << 8);
	unsigned long c1 = block[2] | (block[3] << 8);
	unsigned long palette[4];
	unsigned long bits = block[4] | (block[5] << 8) | ((unsigned long)block[6] << 16) | ((unsigned long)block[7] << 24);
	int index;

	palette[0] = color565(c0);
	palette[1] = color565(c1);
	if (c0 > c1 || !dxt1)
	{
		palette[2] = mix(palette[0], palette[1], 2, 1, 3);
		palette[3] = mix(palette[0], palette[1], 1, 2, 3);
	}
	else
	{
		palette[2] = mix(palette[0], palette[1], 1, 1, 2);
		palette[3] = 0;
	}
	for (index = 0; index < 16; index++)
		colors[index] = palette[(bits >> (index * 2)) & 3];
}

void xgpu_texture_decode_dxt_rows(const struct xgpu_texture_description *description, unsigned long level,
	const unsigned char *source, DWORD *destination, unsigned long block_y0, unsigned long block_y1)
{
	unsigned char kind = format_information(description->format).kind;
	unsigned long width = xgpu_texture_level_dimension(description->width, level);
	unsigned long height = xgpu_texture_level_dimension(description->height, level);
	unsigned long depth = xgpu_texture_level_dimension(description->depth, level);
	unsigned long blocks_x = (width + 3) / 4, blocks_y = (height + 3) / 4;
	unsigned long block_bytes = kind == _texel_dxt1 ? 8 : 16;
	unsigned long z, bx, by, x, y;

	if (block_y1 > blocks_y)
		block_y1 = blocks_y;
	if (block_y0 >= block_y1)
		return;
	for (z = 0; z < depth; z++)
	{
		for (by = block_y0; by < block_y1; by++)
		{
			for (bx = 0; bx < blocks_x; bx++)
			{
				const unsigned char *block = source + ((z * blocks_y + by) * blocks_x + bx) * block_bytes;
				unsigned long colors[16];
				unsigned long alpha[16];
				int index;

				if (kind == _texel_dxt1)
				{
					dxt_color_block(block, TRUE, colors);
					for (index = 0; index < 16; index++)
						alpha[index] = colors[index] >> 24;
				}
				else
				{
					dxt_color_block(block + 8, FALSE, colors);
					if (kind == _texel_dxt3)
					{
						for (index = 0; index < 16; index++)
							alpha[index] = expand4((block[index / 2] >> ((index & 1) * 4)) & 0xf);
					}
					else
					{
						unsigned long a0 = block[0], a1 = block[1], values[8];
						unsigned long long bits = 0;
						int bit;

						for (bit = 0; bit < 6; bit++)
							bits |= (unsigned long long)block[2 + bit] << (bit * 8);
						values[0] = a0;
						values[1] = a1;
						if (a0 > a1)
						{
							for (index = 2; index < 8; index++)
								values[index] = ((8 - index) * a0 + (index - 1) * a1) / 7;
						}
						else
						{
							for (index = 2; index < 6; index++)
								values[index] = ((6 - index) * a0 + (index - 1) * a1) / 5;
							values[6] = 0;
							values[7] = 255;
						}
						for (index = 0; index < 16; index++)
							alpha[index] = values[(bits >> (index * 3)) & 7];
					}
				}
				for (y = 0; y < 4; y++)
				{
					for (x = 0; x < 4; x++)
					{
						unsigned long px = bx * 4 + x, py = by * 4 + y;

						if (px < width && py < height)
						{
							destination[(z * height + py) * width + px] =
								(colors[y * 4 + x] & 0x00ffffffUL) | (alpha[y * 4 + x] << 24);
						}
					}
				}
			}
		}
	}
}

void xgpu_texture_decode_dxt(const struct xgpu_texture_description *description, unsigned long level,
	const unsigned char *source, DWORD *destination)
{
	unsigned long height = xgpu_texture_level_dimension(description->height, level);
	unsigned long blocks_y = (height + 3) / 4;

	xgpu_texture_decode_dxt_rows(description, level, source, destination, 0, blocks_y);
}

/* ---------- an alpha test's coverage (xgpu_coverage.h) */

float xgpu_texture_alpha_coverage(unsigned int format_word, unsigned int size_word, const unsigned char *texels,
	unsigned int reference, unsigned long largest)
{
	struct xgpu_texture_description description;
	unsigned long level = 0, width, height, texel, drawn = 0;
	const unsigned char *source;
	DWORD *decoded;

	xgpu_texture_describe((DWORD)format_word, (DWORD)size_word, &description);
	if (!texels || description.cube_map || description.depth > 1 || !description.width || !description.height ||
		format_information(description.format).kind == _texel_unknown)
	{
		return 1.0f;
	}
	while (level + 1 < description.levels && (xgpu_texture_level_dimension(description.width, level) > largest ||
		xgpu_texture_level_dimension(description.height, level) > largest))
	{
		level++;
	}
	width = xgpu_texture_level_dimension(description.width, level);
	height = xgpu_texture_level_dimension(description.height, level);
	source = texels + xgpu_texture_level_offset(&description, level);
	decoded = malloc(width * height * sizeof(*decoded));
	if (!decoded)
		return 1.0f;
	if (description.compressed)
		xgpu_texture_decode_dxt(&description, level, source, decoded);
	else if (!xgpu_texture_decode_level(&description, level, source, NULL, decoded))
	{
		free(decoded);
		return 1.0f;
	}
	/* (ARGB words) */
	for (texel = 0; texel < width * height; texel++)
		drawn += ((decoded[texel] >> 24) & 0xFFu) > reference;
	free(decoded);
	return (float)drawn / (float)(width * height);
}

/* ---------- a texture's average color (xgpu_coverage.h) */

int xgpu_texture_average_color(unsigned int format_word, unsigned int size_word, const unsigned char *texels,
	unsigned long largest, float linear[3])
{
	struct xgpu_texture_description description;
	unsigned long level = 0, width, height, texel;
	double sums[3] = { 0.0, 0.0, 0.0 };
	float table[256];
	const unsigned char *source;
	DWORD *decoded;
	int channel;

	xgpu_texture_describe((DWORD)format_word, (DWORD)size_word, &description);
	if (!texels || description.cube_map || description.depth > 1 || !description.width || !description.height ||
		format_information(description.format).kind == _texel_unknown)
	{
		return 0;
	}
	while (level + 1 < description.levels && (xgpu_texture_level_dimension(description.width, level) > largest ||
		xgpu_texture_level_dimension(description.height, level) > largest))
	{
		level++;
	}
	width = xgpu_texture_level_dimension(description.width, level);
	height = xgpu_texture_level_dimension(description.height, level);
	source = texels + xgpu_texture_level_offset(&description, level);
	decoded = malloc(width * height * sizeof(*decoded));
	if (!decoded)
		return 0;
	if (description.compressed)
		xgpu_texture_decode_dxt(&description, level, source, decoded);
	else if (!xgpu_texture_decode_level(&description, level, source, NULL, decoded))
	{
		free(decoded);
		return 0;
	}
	for (texel = 0; texel < 256; texel++)
		table[texel] = powf((float)texel / 255.0f, 2.2f);
	/* (ARGB words: blue the lowest byte) */
	for (texel = 0; texel < width * height; texel++)
	{
		sums[0] += table[(decoded[texel] >> 16) & 0xFFu];
		sums[1] += table[(decoded[texel] >> 8) & 0xFFu];
		sums[2] += table[decoded[texel] & 0xFFu];
	}
	free(decoded);
	for (channel = 0; channel < 3; channel++)
		linear[channel] = (float)(sums[channel] / (double)(width * height));
	return 1;
}

/* ---------- a texture's texels at a small level (xgpu_coverage.h) */

void xgpu_texture_texels_free(unsigned long *texels)
{
	free(texels);
}

unsigned long *xgpu_texture_texels(unsigned int format_word, unsigned int size_word, const unsigned char *texels,
	unsigned long largest, unsigned long *width, unsigned long *height)
{
	struct xgpu_texture_description description;
	unsigned long level = 0, texel;
	const unsigned char *source;
	DWORD *decoded;
	unsigned long *out;

	*width = *height = 0;
	xgpu_texture_describe((DWORD)format_word, (DWORD)size_word, &description);
	if (!texels || description.cube_map || description.depth > 1 || description.linear || !description.width ||
		!description.height || format_information(description.format).kind == _texel_unknown)
	{
		return NULL;
	}
	while (level + 1 < description.levels && (xgpu_texture_level_dimension(description.width, level) > largest ||
		xgpu_texture_level_dimension(description.height, level) > largest))
	{
		level++;
	}
	*width = xgpu_texture_level_dimension(description.width, level);
	*height = xgpu_texture_level_dimension(description.height, level);
	source = texels + xgpu_texture_level_offset(&description, level);
	decoded = malloc(*width * *height * sizeof(*decoded));
	out = malloc(*width * *height * sizeof(*out));
	if (!decoded || !out)
	{
		free(decoded);
		free(out);
		return NULL;
	}
	if (description.compressed)
		xgpu_texture_decode_dxt(&description, level, source, decoded);
	else if (!xgpu_texture_decode_level(&description, level, source, NULL, decoded))
	{
		free(decoded);
		free(out);
		return NULL;
	}
	for (texel = 0; texel < *width * *height; texel++)
		out[texel] = (unsigned long)decoded[texel];
	free(decoded);
	return out;
}

/* ---------- levels that keep an alpha test's coverage (xgpu.h) */

void xgpu_texture_coverage_begin(struct xgpu_texture_coverage *coverage, unsigned int pass)
{
	memset(coverage, 0, sizeof(*coverage));
	coverage->pass = pass;
}

void xgpu_texture_coverage_end(struct xgpu_texture_coverage *coverage)
{
	free(coverage->made);
	coverage->made = NULL;
}

/* the level before as made (coverage->made), box-filtered to width by
height: each texel's alpha the mean of those it covers, its colour theirs
weighted by their alphas (their plain mean where all are 0) */
static DWORD *coverage_filter(const struct xgpu_texture_coverage *coverage, unsigned long width, unsigned long height)
{
	unsigned long step_x = coverage->width > width ? 2 : 1, step_y = coverage->height > height ? 2 : 1, x, y;
	DWORD *made = malloc(width * height * sizeof(*made));

	if (!made)
		return NULL;
	for (y = 0; y < height; y++)
	{
		for (x = 0; x < width; x++)
		{
			unsigned long sums[4] = { 0, 0, 0, 0 }, weighted[3] = { 0, 0, 0 }, alpha = 0, count = 0, dx, dy, channel;
			DWORD texel = 0;

			for (dy = 0; dy < step_y; dy++)
			{
				for (dx = 0; dx < step_x; dx++)
				{
					unsigned long sx = x * step_x + dx, sy = y * step_y + dy;
					DWORD source;
					unsigned long a;

					if (sx >= coverage->width)
						sx = coverage->width - 1;
					if (sy >= coverage->height)
						sy = coverage->height - 1;
					source = coverage->made[sy * coverage->width + sx];
					a = source >> 24;
					for (channel = 0; channel < 3; channel++)
					{
						sums[channel] += (source >> (channel * 8)) & 0xff;
						weighted[channel] += ((source >> (channel * 8)) & 0xff) * a;
					}
					alpha += a;
					count++;
				}
			}
			for (channel = 0; channel < 3; channel++)
			{
				unsigned long value = alpha ? (weighted[channel] + alpha / 2) / alpha : (sums[channel] + count / 2) / count;

				texel |= (DWORD)value << (channel * 8);
			}
			texel |= (DWORD)((alpha + count / 2) / count) << 24;
			made[y * width + x] = texel;
		}
	}
	return made;
}

void xgpu_texture_coverage_level(struct xgpu_texture_coverage *coverage, unsigned long level, unsigned long width,
	unsigned long height, DWORD *texels)
{
	unsigned long count = width * height, histogram[257], passing[258], index, cut, best;
	unsigned char scaled[256];
	double wanted, scale;
	DWORD *made;

	if (coverage->failed || !count || coverage->pass < 1 || coverage->pass > 255)
		return;
	if (level == 0)
	{
		unsigned long passed = 0;

		free(coverage->made);
		coverage->made = malloc(count * sizeof(*coverage->made));
		if (!coverage->made)
		{
			coverage->failed = TRUE;
			return;
		}
		memcpy(coverage->made, texels, count * sizeof(*texels));
		for (index = 0; index < count; index++)
			passed += (texels[index] >> 24) >= coverage->pass;
		coverage->share = (double)passed / (double)count;
		coverage->width = width;
		coverage->height = height;
		return;
	}
	/* (none passing, or all: so is each level made from it, as stored) */
	if (!coverage->made || coverage->share <= 0.0 || coverage->share >= 1.0)
		return;
	made = coverage_filter(coverage, width, height);
	if (!made)
	{
		coverage->failed = TRUE;
		return;
	}
	free(coverage->made);
	coverage->made = made;
	coverage->width = width;
	coverage->height = height;
	/* the least alpha cut (1 to 256: none passing) of the made level whose
	texels at or past it are nearest the first's share */
	memset(histogram, 0, sizeof(histogram));
	for (index = 0; index < count; index++)
		histogram[made[index] >> 24]++;
	passing[256] = 0;
	for (index = 256; index-- > 0;)
		passing[index] = passing[index + 1] + histogram[index];
	wanted = coverage->share * (double)count;
	best = 256;
	for (cut = 256; cut >= 1; cut--)
	{
		double off = (double)passing[cut] - wanted, best_off = (double)passing[best] - wanted;

		if ((off < 0 ? -off : off) <= (best_off < 0 ? -best_off : best_off))
			best = cut;
	}
	/* the alphas scaled so that those at or past the cut pass and those
	before it do not (0 stays 0) */
	scale = ((double)coverage->pass - 0.5) / ((double)best - 0.5);
	for (index = 0; index < 256; index++)
	{
		double value = (double)index * scale + 0.5;
		unsigned long rounded = value >= 255.0 ? 255 : (unsigned long)value;

		if (index >= best && rounded < coverage->pass)
			rounded = coverage->pass;
		else if (index < best && rounded >= coverage->pass)
			rounded = coverage->pass - 1;
		scaled[index] = (unsigned char)rounded;
	}
	for (index = 0; index < count; index++)
	{
		DWORD alpha = scaled[made[index] >> 24];

		/* (passed now, cut out as stored: the first level's colour there) */
		if (alpha >= coverage->pass && (texels[index] >> 24) < coverage->pass)
			texels[index] = (made[index] & 0x00ffffffu) | (alpha << 24);
		else
			texels[index] = (texels[index] & 0x00ffffffu) | (alpha << 24);
	}
}
