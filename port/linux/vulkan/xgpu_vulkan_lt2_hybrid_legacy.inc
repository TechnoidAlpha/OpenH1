/*
XGPU_VULKAN_LT2_HYBRID_LEGACY.INC

Included by xgpu_vulkan_lt2_bake.c -- Legacy Hybrid Static Lightmap Lattice Baker & Disk Cache:
  - Hybrid lattice disk cache (.bin header/key/reader/writer/diff: lt2_bake_kernels,
    lt2_bake_code, lt2_bake_path, lt2_bake_key, lt2_bake_reader, lt2_bake_open,
    lt2_bake_read_done, lt2_bake_read_stop, lt2_bake_upload, lt2_bake_set_*,
    lt2_bake_against, lt2_bake_differ, lt2_bake_write, lt2_bake_writer*, lt2_bake_save,
    lt2_bake_audit_dump)
  - Hybrid lattice GPU dispatch and slice scheduler (lt2_bake_run, lt2_bake_all,
    lt2_bake_every, lt2_bake_start, lt2_bake_empty, lt2_bake_full, lt2_bake_again,
    lt2_bake_boxes, lt2_bake_timing*, lt2_bake_round_end, lt2_bake_lights_bound,
    lt2_bake_near, lt2_bake_slice)
  - Hybrid texel buffer allocation, anchor alpha/power passes, and still-image draw
    (lt2_bake_alpha_and_power, lt2_bake_show, lt2_bake_texel_buffers, lt2_bake_alpha,
    lt2_bake_power, xgpu_vulkan_lt2_still_draw)
*/

/* the file: this, the still set's entries (still of them), the packed
texels (texels of them, 32 bytes each) */
struct lt2_bake_file_header
{
	char magic[8];
	uint32_t version, texels, triangles, samples;
	uint64_t key[2];
	uint32_t still, unused;
};

struct lt2_bake_file_still
{
	uint64_t signature;
	float box[2][3];
};

/* the still set a whole bake began with (what its file keeps), and the one
a file read was baked with */
static struct lt2_bake_file_still baked_set[LT2_BAKE_STILL_MOST], file_set[LT2_BAKE_STILL_MOST],
	read_set[LT2_BAKE_STILL_MOST];
static uint32_t baked_set_count, file_set_count, read_set_count;
/* (the lattice file_set is of: its making's number) */
static uint64_t file_set_made;

/* the file's texels read on a thread of their own (the render thread
uploads them once it is done): the open file, the words (the pack image's
size, its tail zeros) and the bytes to read */
static struct
{
	pthread_mutex_t lock;
	pthread_t thread;
	int running, done, ok;
	FILE *file;
	uint32_t *words;
	size_t bytes;
	uint32_t height;
	char path[1200];
} loader = { .lock = PTHREAD_MUTEX_INITIALIZER };

/* a whole bake's file written on a thread of its own, from its readback
(one at a time) */
struct lt2_bake_saving
{
	struct xgpu_vulkan_readback *readback;
	struct lt2_bake_file_header header;
	struct lt2_bake_file_still *set;
	char path[1200];
};

static struct
{
	pthread_mutex_t lock;
	pthread_t thread;
	int running, done;
} saver = { .lock = PTHREAD_MUTEX_INITIALIZER };

static void lt2_bake_alpha_and_power(int *alpha, int *power)
{
	*alpha = bake.alpha_made && bake.alpha_serial == bake.serial;
	*power = bake.power_made && bake.power_serial == bake.serial;
}

/* a bake done (whole, its file's light frozen, its glows' share and its
suns apart made, nothing more under way): copied to the bake shown, which
the readers read from the next work on; once a bake */
static void lt2_bake_show(struct xgpu_vulkan_lt2_frame *frame)
{
	int alpha, power;

	if (bake.state != LT2_BAKE_WHOLE || bake.list_mode || bake.refreeze || bake.loading ||
		(bake.shown_held && bake.shown_serial == bake.serial))
		return;
	lt2_bake_alpha_and_power(&alpha, &power);
	if (bake.anchor_on && (!alpha || (bake.remaster && !power)))
		return;
	if (!xgpu_vulkan_lt2_copy(frame, bake.texels, bake.texels_shown, bake.texels_bytes) ||
		!xgpu_vulkan_lt2_copy(frame, bake.lamps, bake.lamps_shown, bake.lamps_bytes))
		return;
	if (!bake.shown_held)
		host_logf(HOST_LOG_INFO, "vulkan: lt2 bake: shown (a bake under way from now on is not, till it is done)");
	bake.shown_held = 1;
	bake.shown_serial = bake.serial;
	bake.shown_alpha = alpha;
	bake.shown_power = power;
}

/* ---------- the disk cache */

/* the bake's own kernels */
static const char *const lt2_bake_kernels[] = { "lt2_bake.comp", "lt2_bake_clear.comp", "lt2_bake_freeze.comp",
	"lt2_bake_smooth.comp", "lt2_bake_stitch.comp", "lt2_bake_pack.comp", "lt2_bake_unpack.comp",
	"lt2_bake_near.comp" };

static void lt2_bake_code(uint64_t hash[2])
{
	lt2_bake_kernels_hash(hash, lt2_bake_kernels, sizeof(lt2_bake_kernels) / sizeof(lt2_bake_kernels[0]));
}

static int lt2_bake_path(char *path, size_t size)
{
	char folder[1024];

	if (!lt2_bake_folder(folder, sizeof(folder)))
		return 0;
	snprintf(path, size, "%s/%016llx%016llx.bin", folder, (unsigned long long)bake.key[0],
		(unsigned long long)bake.key[1]);
	return 1;
}

/* the key of the bake of this lattice with these lights: the bake's version and settings, the structure, the lamps and
suns, the kernels' code */
static void lt2_bake_key(void)
{
	uint32_t settings[3];

	lt2_bake_hash_start(bake.key);
	settings[0] = LT2_BAKE_VERSION;
	settings[1] = bake.samples;
	settings[2] = bake.count;
	lt2_bake_hash(bake.key, settings, sizeof(settings));
	lt2_bake_hash(bake.key, bake.geometry, sizeof(bake.geometry));
	lt2_bake_hash(bake.key, bake.lights, sizeof(bake.lights));
	lt2_bake_code(bake.key);
}

/* the pack image's rows for count texels (two pixels each) */
static uint32_t lt2_bake_pack_height(uint32_t count)
{
	return (2u * count + LT2_BAKE_PACK_WIDTH - 1u) / LT2_BAKE_PACK_WIDTH;
}

static void *lt2_bake_reader(void *unused)
{
	size_t got = fread(loader.words, 1, loader.bytes, loader.file);

	(void)unused;
	fclose(loader.file);
	pthread_mutex_lock(&loader.lock);
	loader.ok = got == loader.bytes;
	loader.done = 1;
	pthread_mutex_unlock(&loader.lock);
	return NULL;
}

/* the file of bake.key opened, its header and still set read (into
read_set), its texels' reading begun on a thread of its own: TRUE where
there is one of this key */
static int lt2_bake_open(void)
{
	struct lt2_bake_file_header header;
	FILE *file;
	uint32_t height;

	if (loader.running || !lt2_bake_path(loader.path, sizeof(loader.path)))
		return 0;
	file = fopen(loader.path, "rb");
	if (!file)
		return 0;
	height = lt2_bake_pack_height(bake.count);
	if (fread(&header, sizeof(header), 1, file) != 1 || memcmp(header.magic, LT2_BAKE_MAGIC, 8) ||
		header.version != LT2_BAKE_VERSION || header.texels != bake.count || header.triangles != bake.triangles ||
		header.key[0] != bake.key[0] || header.key[1] != bake.key[1] || header.still > LT2_BAKE_STILL_MOST ||
		fread(read_set, sizeof(read_set[0]), header.still, file) != header.still ||
		!(loader.words = calloc((size_t)LT2_BAKE_PACK_WIDTH * height, 16u)))
	{
		fclose(file);
		return 0;
	}
	read_set_count = header.still;
	loader.file = file;
	loader.bytes = (size_t)bake.count * 32u;
	loader.height = height;
	loader.done = loader.ok = 0;
	if (pthread_create(&loader.thread, NULL, lt2_bake_reader, NULL))
	{
		fclose(file);
		free(loader.words);
		loader.words = NULL;
		return 0;
	}
	loader.running = 1;
	return 1;
}

/* the reader's thread ended (waited for where wait), its words kept: 1
read, 0 not, -1 still reading */
static int lt2_bake_read_done(int wait)
{
	int done, ok;

	if (!loader.running)
		return 0;
	pthread_mutex_lock(&loader.lock);
	done = loader.done;
	ok = loader.ok;
	pthread_mutex_unlock(&loader.lock);
	if (!done && !wait)
		return -1;
	pthread_join(loader.thread, NULL);
	loader.running = 0;
	return ok || loader.ok;
}

/* a read under way let go of (a new lattice) */
static void lt2_bake_read_stop(void)
{
	if (loader.running)
		(void)lt2_bake_read_done(1);
	free(loader.words);
	loader.words = NULL;
	bake.loading = 0;
	if (bake.load_image)
	{
		xgpu_vulkan_lt2_image_free(bake.load_image);
		bake.load_image = NULL;
	}
}

/* the read words uploaded into the pack image (bake.load_image), for the
draw to unpack (in _begin: before the frame's dispatches) */
static int lt2_bake_upload(void)
{
	uint32_t row, rows = 128u, row_bytes = LT2_BAKE_PACK_WIDTH * 16u;

	bake.load_image = xgpu_vulkan_lt2_image(NULL, XGPU_VULKAN_FORMAT_RGBA32_UINT, LT2_BAKE_PACK_WIDTH, loader.height);
	if (bake.load_image)
		for (row = 0; row < loader.height; row += rows)
		{
			uint32_t n = loader.height - row < rows ? loader.height - row : rows;

			xgpu_vulkan_image_upload(bake.load_image, 0, 0, 0, row, 0, LT2_BAKE_PACK_WIDTH, n, 1,
				(const unsigned char *)loader.words + (size_t)row * row_bytes, row_bytes, n * row_bytes);
		}
	free(loader.words);
	loader.words = NULL;
	return bake.load_image != NULL;
}

/* the scene's still set (the last xgpu_vulkan_rt_store_still's) into set */
static uint32_t lt2_bake_set_now(struct lt2_bake_file_still *set)
{
	static uint64_t signatures[LT2_BAKE_STILL_MOST];
	static float boxes[LT2_BAKE_STILL_MOST][2][3];
	int count = xgpu_vulkan_rt_store_still_entries(signatures, boxes, LT2_BAKE_STILL_MOST), index;

	for (index = 0; index < count; index++)
	{
		set[index].signature = signatures[index];
		memcpy(set[index].box, boxes[index], sizeof(boxes[index]));
	}
	return (uint32_t)count;
}

/* (the room within which a member of the scene's still set is the one of
the bake's whose box is that far apart at most: LT2_BAKE_SAME_BOX) */
#define LT2_BAKE_SAME_BOX (1.0f / 32.0f)

static int lt2_bake_still_order(const void *a, const void *b)
{
	uint64_t x = ((const struct lt2_bake_file_still *)a)->signature,
		y = ((const struct lt2_bake_file_still *)b)->signature;

	return x < y ? -1 : x > y;
}

/* the members of the scene's still set (sorted by signature) that are the
bake's own (file_set's) a float's width apart taken by its signatures: a
member the bake's set lacks, and one of the bake's the scene lacks, of the
same kind (a placed object's held or not, the signature's lowest bit) whose
boxes are the same to LT2_BAKE_SAME_BOX, well under a lightmap texel. A
signature hashes the transform's bits, and they are not the same from one
load to the next: b40's BSP 3's three stacked placed objects were held a
float's width apart at each load (their boxes the same to a thousandth), so
the set read from the file differed from the scene's by them (three come,
three held) at every load, a third of the BSP's texels baked again, and the
file's set grew by three held at each. The count taken */
static int lt2_bake_set_as_file(struct lt2_bake_file_still *now, uint32_t count)
{
	static uint32_t lone_now[LT2_BAKE_STILL_MOST], lone_file[LT2_BAKE_STILL_MOST];
	uint32_t a = 0, b = 0, nows = 0, files = 0, i, j;
	int taken = 0;

	if (file_set_made != bake.made)
		return 0;
	while (a < file_set_count || b < count)
	{
		if (b == count || (a < file_set_count && file_set[a].signature < now[b].signature))
			lone_file[files++] = a++;
		else if (a == file_set_count || now[b].signature < file_set[a].signature)
			lone_now[nows++] = b++;
		else
		{
			a++;
			b++;
		}
	}
	for (i = 0; i < nows; i++)
	{
		struct lt2_bake_file_still *one = &now[lone_now[i]];

		for (j = 0; j < files; j++)
		{
			const struct lt2_bake_file_still *theirs = lone_file[j] < file_set_count ? &file_set[lone_file[j]] : NULL;
			int corner, axis, near = theirs && !((theirs->signature ^ one->signature) & 1ull);

			for (corner = 0; near && corner < 2; corner++)
				for (axis = 0; axis < 3; axis++)
					near = near && fabsf(theirs->box[corner][axis] - one->box[corner][axis]) <= LT2_BAKE_SAME_BOX;
			if (!near)
				continue;
			one->signature = theirs->signature;
			memcpy(one->box, theirs->box, sizeof(one->box));
			/* (each of the bake's taken once) */
			lone_file[j] = file_set_count;
			taken++;
			break;
		}
	}
	if (taken)
		qsort(now, count, sizeof(now[0]), lt2_bake_still_order);
	return taken;
}

/* the scene's still set into set, with the placed objects the bake holds of
the same lattice that are not there now (lt2_bake_against's, kept across a
whole bake made again: a placed object is judged once a lattice, its going
no bake to make, so a10's taken away as its play begins are not missed at
its next load) */
static uint32_t lt2_bake_set_held(struct lt2_bake_file_still *set)
{
	static struct lt2_bake_file_still now[LT2_BAKE_STILL_MOST];
	uint32_t count = lt2_bake_set_now(now), a = 0, b = 0, made = 0;

	if (file_set_made != bake.made)
		file_set_count = 0;
	(void)lt2_bake_set_as_file(now, count);
	while ((a < file_set_count || b < count) && made < LT2_BAKE_STILL_MOST)
	{
		if (b == count || (a < file_set_count && file_set[a].signature < now[b].signature))
		{
			if (file_set[a].signature & 1ull)
				set[made++] = file_set[a];
			a++;
		}
		else
		{
			if (a < file_set_count && now[b].signature == file_set[a].signature)
				a++;
			set[made++] = now[b++];
		}
	}
	return made;
}

/* what of the still set differs from what the bake shown holds (file_set:
a whole bake's at its start, a file's, and the changes since), both sorted
by signature, baked again in its boxes (bake_changed's), and file_set made
the scene's: what came, and what went but a placed object's
(xgpu_vulkan_rt.c's signature's lowest bit), which the bake keeps while
it is not there, as rt_held keeps one that moved: a script's placed
objects made some ticks after the loading screen let go (a10's at tick
3), or taken away, are no bake to make again. The boxes' count; *held
the placed ones kept */
static int lt2_bake_against(int *held, int *came)
{
	static struct lt2_bake_file_still now[LT2_BAKE_STILL_MOST], kept[LT2_BAKE_STILL_MOST];
	static float boxes[LT2_BAKE_BOXES + 1][2][3];
	uint32_t count = lt2_bake_set_now(now), a = 0, b = 0, made = 0;
	int found = 0, keeping = 0, coming = 0, taken = lt2_bake_set_as_file(now, count);
	static int taken_said;

	while (a < file_set_count || b < count)
	{
		const struct lt2_bake_file_still *one;

		if (b == count || (a < file_set_count && file_set[a].signature < now[b].signature))
		{
			one = &file_set[a++];
			/* (a placed object's, not there now: kept) */
			if (one->signature & 1ull)
			{
				if (made < LT2_BAKE_STILL_MOST)
					kept[made++] = *one;
				keeping++;
				continue;
			}
		}
		else if (a == file_set_count || now[b].signature < file_set[a].signature)
		{
			one = &now[b++];
			if (made < LT2_BAKE_STILL_MOST)
				kept[made++] = *one;
			coming++;
		}
		else
		{
			if (made < LT2_BAKE_STILL_MOST)
				kept[made++] = now[b];
			a++;
			b++;
			continue;
		}
		if (found <= LT2_BAKE_BOXES)
			memcpy(boxes[found], one->box, sizeof(one->box));
		found++;
	}
	if (taken && taken_said < 8)
	{
		taken_said++;
		host_logf(HOST_LOG_INFO, "vulkan: lt2 bake: %d of the still set the bake's own, their boxes within %g of its",
			taken, (double)LT2_BAKE_SAME_BOX);
	}
	memcpy(file_set, kept, sizeof(kept[0]) * made);
	file_set_count = made;
	file_set_made = bake.made;
	if (held)
		*held = keeping;
	if (came)
		*came = coming;
	if (found)
		xgpu_vulkan_lt2_bake_changed((const float (*)[2][3])boxes, found <= LT2_BAKE_BOXES ? found :
			LT2_BAKE_BOXES + 1);
	return found;
}

/* the still set compared with the bake's own once steady (lt2_bake_against),
said where it differs */
static void lt2_bake_differ(void)
{
	uint32_t had = file_set_count;
	int held = 0, came = 0, found = lt2_bake_against(&held, &came);

	bake.differ = 0;
	if (!found)
	{
		if (held)
			host_logf(HOST_LOG_INFO, "vulkan: lt2 bake: the still set as the bake's, %d placed objects of it not "
				"there yet held", held);
		return;
	}
	host_logf(HOST_LOG_INFO, "vulkan: lt2 bake: %d of the still set differ%s from the bake's %u (%d come, %d gone; "
		"%d placed objects of it not there held): baked again there", found, found == 1 ? "s" : "", had, came,
		found - came, held);
}

/* ---------- dispatching */

static int lt2_bake_run(struct xgpu_vulkan_lt2_frame *frame, const char *kernel, uint32_t first, uint32_t count,
	uint32_t flags, uint32_t extra, int written)
{
	uint32_t own[4], groups[3], blocks = (count + 63u) / 64u;

	if (!count)
		return 1;
	own[0] = first;
	own[1] = count;
	own[2] = flags;
	own[3] = extra;
	groups[0] = blocks < LT2_BAKE_ROW_GROUPS ? blocks : LT2_BAKE_ROW_GROUPS;
	groups[1] = (blocks + LT2_BAKE_ROW_GROUPS - 1u) / LT2_BAKE_ROW_GROUPS;
	groups[2] = 1;
	return xgpu_vulkan_lt2_dispatch(frame, kernel, groups, own, sizeof(own), &written, 1);
}

/* the bake's work over its texels (a run of them, or the list's) */
static int lt2_bake_all(struct xgpu_vulkan_lt2_frame *frame, const char *kernel, uint32_t flags)
{
	return lt2_bake_run(frame, kernel, 0u, bake.list_mode ? bake.list_count : bake.count,
		flags | (bake.list_mode ? LT2_BAKE_FROM_LIST : 0u), 0u, LT2_WRITES_BUFFER(LT2_BUFFER_OWN_STILL));
}

/* the bake's work over every texel, whatever its list (extra: own.work's w) */
static int lt2_bake_every(struct xgpu_vulkan_lt2_frame *frame, const char *kernel, uint32_t flags, uint32_t extra)
{
	return lt2_bake_run(frame, kernel, 0u, bake.count, flags, extra, LT2_WRITES_BUFFER(LT2_BUFFER_OWN_STILL));
}

/* ---------- the bake's steps */

/* a bake to start at the frame's draw (all the texels, or the list's).
Where the texels hold a bake to show, it starts from their means as one
sample each (LT2_BAKE_SEED), which the still image goes on showing (the
whole bake's preview, the list's texels as they were): never a dark frame
for a bake; else from nothing, its first pass made in its first frame */
static void lt2_bake_start(int list_mode)
{
	bake.state = LT2_BAKE_STARTING;
	bake.list_mode = list_mode;
	bake.pass = bake.next = 0;
	bake.frozen = 0;
	bake.end_step = 0;
	bake.save_pending = 0;
	/* (with a bake shown held apart, from nothing: what the texels held is
	not shown, and the bake is the same whatever came before it) */
	bake.seed = bake.shown && !bake.shown_held;
	bake.said_baking = 0;
	/* (a whole bake: the still set it begins with, what its file keeps and
	what the scene's is compared with once steady, lt2_bake_differ) */
	if (!list_mode)
	{
		baked_set_count = lt2_bake_set_held(baked_set);
		memcpy(file_set, baked_set, sizeof(baked_set[0]) * baked_set_count);
		file_set_count = baked_set_count;
		file_set_made = bake.made;
		bake.differ = 1;
	}
}

/* its texels emptied, or seeded (a dispatch: the draw's) */
static void lt2_bake_empty(struct xgpu_vulkan_lt2_frame *frame)
{
	if (bake.list_mode || bake.seed)
	{
		if (!lt2_bake_all(frame, "lt2_bake_clear.comp", bake.seed ? LT2_BAKE_SEED : 0u))
			return;
	}
	else
		xgpu_vulkan_lt2_fill(frame, LT2_BUFFER_OWN_STILL, 0u, bake.count * LT2_BAKE_TEXEL_BYTES, 0u);
	/* (the audit's halves emptied for a whole bake) */
	if (bake.audit_at && !bake.list_mode)
	{
		struct timespec now;

		xgpu_vulkan_lt2_fill(frame, LT2_BUFFER_OWN_STILL, bake.audit_at * 4u, bake.count * 16u, 0u);
		clock_gettime(CLOCK_MONOTONIC, &now);
		bake.audit_begun = (double)now.tv_sec + (double)now.tv_nsec * 1.0e-9;
	}
	bake.seed = 0;
	bake.state = LT2_BAKE_BAKING;
}

/* a whole bake begun with the lights as they are (a new lattice's at its
first frame, or again: other lights): its key, its file read beside it
where there is one (the bake shown till it is) */
static void lt2_bake_full(void)
{
	lt2_bake_key();
	lt2_bake_read_stop();
	if (lt2_bake_open())
		bake.loading = 1;
	bake.boxes_count = bake.boxes_all = 0;
	lt2_bake_start(0);
}

/* a whole bake made again for what changed since the bake shown
(lt2_bake_boxes): its key the lights it bakes, and its file read where
that key is not the bake shown's (lights first seen in play: d20's BSP 3's
that a script takes away). Under the bake shown's own key the file is
that bake, or one whose still set differs from the scene's, which is what
asked for this bake: read again, it was shown in place of it and differed
again, a whole bake asked for and the file read at each frame (b40's BSP
3 at its second load, its set 3 placed objects apart, the boxes over a
third of its texels: 500 times a run, the bake in flux). It is made, and
written under that key with its own set (baked_set), which the next load
reads and agrees with */
static void lt2_bake_again(void)
{
	uint64_t shown[2];

	memcpy(shown, bake.key, sizeof(shown));
	lt2_bake_key();
	if (memcmp(shown, bake.key, sizeof(shown)))
	{
		lt2_bake_full();
		return;
	}
	lt2_bake_read_stop();
	bake.boxes_count = bake.boxes_all = 0;
	lt2_bake_start(0);
}

/* a list bake of the boxes kept (or a whole one); its list written (in
_begin: before any of the frame's dispatches names the buffer) */
static void lt2_bake_boxes(void)
{
	uint32_t *list;
	uint32_t found;

	if (!bake.boxes_count && !bake.boxes_all)
		return;
	/* (a whole bake again, as a new lattice's: its key the lights it bakes,
	its file read where there is one. It was the key of the lights the bake
	began with, so a set changed in play wrote its bake under the load's
	key, and the next load read it as the load's; and a change that comes
	at each play (d20's BSP 3's lights a script takes away as its play
	begins) is now read from its file the next time, not baked again) */
	if (bake.boxes_all)
	{
		bake.boxes_all = bake.boxes_count = 0;
		lt2_bake_again();
		return;
	}
	list = malloc(sizeof(uint32_t) * bake.count);
	found = list ? xgpu_vulkan_rt_store_texels_in((const float (*)[2][3])bake.boxes, bake.boxes_count, list,
		bake.count) : bake.count + 1u;
	bake.boxes_count = 0;
	/* (more than a third of the texels: the whole bake again, cheaper than
	a list and as good) */
	if (found > bake.count / 3u)
	{
		free(list);
		lt2_bake_again();
		return;
	}
	if (found)
	{
		xgpu_vulkan_buffer_write(bake.list, 0, list, found * (uint32_t)sizeof(uint32_t), 0);
		bake.list_count = found;
		host_logf(HOST_LOG_INFO, "vulkan: lt2 bake: %u texels in the changed boxes baked again", found);
		lt2_bake_start(1);
	}
	free(list);
}

/* the file written: whole under another name, then renamed (a process
killed while it writes leaves no file); TRUE written */
static int lt2_bake_write(const char *path, const struct lt2_bake_file_header *header,
	const struct lt2_bake_file_still *set, const void *texels)
{
	char temporary[1300];
	FILE *file;
	int saved = 0;

	snprintf(temporary, sizeof(temporary), "%s.tmp", path);
	file = fopen(temporary, "wb");
	if (!file)
		return 0;
	{
		int written = fwrite(header, sizeof(*header), 1, file) == 1 &&
			fwrite(set, sizeof(set[0]), header->still, file) == header->still &&
			fwrite(texels, 32u, header->texels, file) == header->texels;

		if (!fclose(file) && written)
		{
			remove(path);
			saved = !rename(temporary, path);
		}
	}
	if (!saved)
		remove(temporary);
	return saved;
}

static void lt2_bake_said_written(int saved, uint32_t texels, const char *path)
{
	if (saved)
		host_logf(HOST_LOG_INFO, "vulkan: lt2 bake: %u texels written to %s", texels, path);
	else
		host_logf(HOST_LOG_WARN, "vulkan: lt2 bake: not written to %s", path);
}

static void *lt2_bake_writer(void *argument)
{
	struct lt2_bake_saving *saving = argument;
	const void *texels = xgpu_vulkan_readback_wait(saving->readback);

	if (texels)
		lt2_bake_said_written(lt2_bake_write(saving->path, &saving->header, saving->set, texels),
			saving->header.texels, saving->path);
	xgpu_vulkan_readback_release(saving->readback);
	free(saving->set);
	free(saving);
	pthread_mutex_lock(&saver.lock);
	saver.done = 1;
	pthread_mutex_unlock(&saver.lock);
	return NULL;
}

/* the writer's thread ended (TRUE: none under way) */
static int lt2_bake_writer_free(void)
{
	int done;

	if (!saver.running)
		return 1;
	pthread_mutex_lock(&saver.lock);
	done = saver.done;
	pthread_mutex_unlock(&saver.lock);
	if (!done)
		return 0;
	pthread_join(saver.thread, NULL);
	saver.running = 0;
	return 1;
}

/* the whole bake packed and read back without waiting for the GPU, then
written to its file on a thread of its own (or, where no readback can be
had, read back waiting for the GPU and written now) */
/* the bake audit (HALO_LT2_AUDIT, tools/lt2_audit.py): a whole bake's
summary written into the folder, beside the structure's mesh and the
lamps (xgpu_vulkan_rt_store_dump) and its numbers: bsp-<n>.audit, its
"LT2AUD01", texels and triangles, then each texel's two words' quads of
lt/lt2_bake_audit.comp; bsp-<n>-<triangles>.bin; bsp-<n>.json. The game
is the same with it unset; set, the bake keeps its halves and the frame
the summary is made in waits for it (a debug run's) */
static void lt2_bake_audit_dump(struct xgpu_vulkan_lt2_frame *frame)
{
	struct xgpu_vulkan_image *pack;
	uint32_t *words = NULL, header[4], height = lt2_bake_pack_height(bake.count);
	char path[700];
	struct timespec now;
	double seconds;
	FILE *file;

	bake.audit_pending = 0;
	pack = xgpu_vulkan_lt2_image(NULL, XGPU_VULKAN_FORMAT_RGBA32_UINT, LT2_BAKE_PACK_WIDTH, height);
	if (!pack)
		return;
	xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_OWN_STILL, pack);
	if (lt2_bake_run(frame, "lt2_bake_audit.comp", 0u, bake.count, bake.audit_at, LT2_BAKE_PACK_WIDTH,
		LT2_IMAGE_OWN_STILL) && xgpu_vulkan_read_words(pack, 0, &words) > 0 && words)
	{
		snprintf(path, sizeof(path), "%s/bsp-%d.audit", bake.audit_dir, bake.audit_count);
		file = fopen(path, "wb");
		if (file)
		{
			memcpy(header, "LT2AUD01", 8);
			header[2] = bake.count;
			header[3] = bake.triangles;
			fwrite(header, 4, 4, file);
			fwrite(words, 32, bake.count, file);
			fclose(file);
		}
		snprintf(path, sizeof(path), "%s/bsp-%d", bake.audit_dir, bake.audit_count);
		(void)xgpu_vulkan_rt_store_dump(path, lamp_words, bake.lamp_used);
		clock_gettime(CLOCK_MONOTONIC, &now);
		seconds = (double)now.tv_sec + (double)now.tv_nsec * 1.0e-9;
		snprintf(path, sizeof(path), "%s/bsp-%d.json", bake.audit_dir, bake.audit_count);
		file = fopen(path, "w");
		if (file)
		{
			fprintf(file, "{\"mesh\": %u, \"triangles\": %u, \"texels\": %u, \"samples\": %u, \"geometry\": "
				"\"%016llx\", \"lamps\": %u, \"emitters\": %u, \"self_lit\": %u, \"still_lights\": %u, "
				"\"suns_and_sky\": %u, \"glows\": %d, \"ms_per_million\": %.4f, \"gpu_seconds\": %.3f, "
				"\"seconds_lattice_to_whole\": %.2f, \"seconds_bake\": %.2f, \"texels_buffer_bytes\": %llu, "
				"\"lamps_buffer_bytes\": %llu, \"lattice_room\": %u, \"near_room\": %u}\n", bake.mesh,
				bake.triangles, bake.count, bake.samples, (unsigned long long)bake.geometry[0], bake.lamp_count,
				bake.parts[0], bake.parts[2], bake.parts[3], bake.parts[4], bake.glow_count, bake.ms_per_million,
				bake.ms_per_million * (double)bake.count * (double)bake.samples * 1.0e-9, seconds - bake.audit_lattice,
				seconds - bake.audit_begun, (unsigned long long)(bake.room + lt2_bake_alpha_texels(bake.room)) *
				LT2_BAKE_TEXEL_BYTES + (unsigned long long)bake.room * 16u, (unsigned long long)(LT2_BAKE_LAMP_WORDS +
				bake.near_room * LT2_BAKE_NEAR) * 4u, bake.room, bake.near_room);
			fclose(file);
		}
		host_logf(HOST_LOG_WARN, "vulkan: lt2 bake: audit %d written (%u texels, %u triangles)", bake.audit_count,
			bake.count, bake.triangles);
		bake.audit_count++;
	}
	free(words);
	xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_OWN_STILL, NULL);
	xgpu_vulkan_lt2_image_free(pack);
}

static void lt2_bake_save(struct xgpu_vulkan_lt2_frame *frame)
{
	struct xgpu_vulkan_image *pack;
	struct lt2_bake_saving *saving;
	char path[1200];
	int format;

	/* (one file at a time: the next frame's, once the last is written) */
	if (!lt2_bake_writer_free())
		return;
	bake.save_pending = 0;
	if (!lt2_bake_path(path, sizeof(path)))
		return;
	saving = calloc(1, sizeof(*saving));
	if (saving)
		saving->set = malloc(sizeof(baked_set[0]) * (baked_set_count ? baked_set_count : 1u));
	pack = xgpu_vulkan_lt2_image(NULL, XGPU_VULKAN_FORMAT_RGBA32_UINT, LT2_BAKE_PACK_WIDTH,
		lt2_bake_pack_height(bake.count));
	if (!saving || !saving->set || !pack)
		goto failed;
	memcpy(saving->header.magic, LT2_BAKE_MAGIC, 8);
	saving->header.version = LT2_BAKE_VERSION;
	saving->header.texels = bake.count;
	saving->header.triangles = bake.triangles;
	saving->header.samples = bake.samples;
	saving->header.key[0] = bake.key[0];
	saving->header.key[1] = bake.key[1];
	saving->header.still = baked_set_count;
	memcpy(saving->set, baked_set, sizeof(baked_set[0]) * baked_set_count);
	snprintf(saving->path, sizeof(saving->path), "%s", path);
	xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_OWN_STILL, pack);
	if (!lt2_bake_run(frame, "lt2_bake_pack.comp", 0u, bake.count, 0u, LT2_BAKE_PACK_WIDTH, LT2_IMAGE_OWN_STILL))
		goto failed;
	saving->readback = xgpu_vulkan_readback_begin(pack, 0, &format);
	if (saving->readback)
	{
		saver.done = 0;
		if (!pthread_create(&saver.thread, NULL, lt2_bake_writer, saving))
		{
			saver.running = 1;
			saving = NULL;
		}
		else
		{
			xgpu_vulkan_readback_release(saving->readback);
			saving->readback = NULL;
		}
	}
	if (saving)
	{
		uint32_t *words = NULL;

		if (xgpu_vulkan_read_words(pack, 0, &words) > 0 && words)
			lt2_bake_said_written(lt2_bake_write(path, &saving->header, saving->set, words), bake.count, path);
		else
			lt2_bake_said_written(0, bake.count, path);
		free(words);
	}
failed:
	if (saving)
	{
		free(saving->set);
		free(saving);
	}
	if (pack)
	{
		xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_OWN_STILL, NULL);
		xgpu_vulkan_lt2_image_free(pack);
	}
}

/* the bake's timestamps' pool and functions, once (FALSE: no timing: the
slice its least budget's at a guessed rate) */
static int lt2_bake_timing(void)
{
	struct xgpu_vulkan_fsr_device device;
	PFN_vkCreateQueryPool create;
	VkQueryPoolCreateInfo info;

	if (bake.queries || bake.timing_tried)
		return bake.queries != VK_NULL_HANDLE;
	bake.timing_tried = 1;
	if (!(xgpu_vulkan_rt_timestamp_period() > 0.0f))
		return 0;
	xgpu_vulkan_lt2_device(&device);
	bake.device = device.device;
	create = (PFN_vkCreateQueryPool)device.get_device_proc_addr(device.device, "vkCreateQueryPool");
	bake.write_timestamp = (PFN_vkCmdWriteTimestamp)device.get_device_proc_addr(device.device, "vkCmdWriteTimestamp");
	bake.reset_queries = (PFN_vkCmdResetQueryPool)device.get_device_proc_addr(device.device, "vkCmdResetQueryPool");
	bake.query_results = (PFN_vkGetQueryPoolResults)device.get_device_proc_addr(device.device,
		"vkGetQueryPoolResults");
	if (!create || !bake.write_timestamp || !bake.reset_queries || !bake.query_results)
		return 0;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
	info.queryType = VK_QUERY_TYPE_TIMESTAMP;
	info.queryCount = 2u * LT2_BAKE_TIMED;
	if (create(bake.device, &info, NULL, &bake.queries) != VK_SUCCESS)
		bake.queries = VK_NULL_HANDLE;
	return bake.queries != VK_NULL_HANDLE;
}

/* a timestamp of the slot's (0 its first, 1 its last), outside the passes,
in the stream's order (the first resets the pair) */
static void lt2_bake_stamp(int slot, int last)
{
	VkCommandBuffer commands;

	xgpu_vulkan_outside_kernel("lt2 bake time");
	commands = xgpu_vulkan_outside_begin(NULL, 0, NULL, 0);
	if (!last)
		bake.reset_queries(commands, bake.queries, (uint32_t)(2 * slot), 2);
	bake.write_timestamp(commands, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, bake.queries, (uint32_t)(2 * slot + last));
	xgpu_vulkan_outside_end(commands);
	xgpu_vulkan_outside_kernel(NULL);
}

/* the slots the GPU is past read: each one's milliseconds a million samples,
the measure kept as a mean that follows the last few */
static void lt2_bake_timing_read(void)
{
	uint64_t completed = xgpu_vulkan_completed();
	int slot;

	for (slot = 0; slot < LT2_BAKE_TIMED; slot++)
	{
		uint64_t stamps[2];
		double ms;

		if (!bake.timed_serial[slot] || bake.timed_serial[slot] > completed)
			continue;
		if (bake.query_results(bake.device, bake.queries, (uint32_t)(2 * slot), 2, sizeof(stamps), stamps,
			sizeof(stamps[0]), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS && stamps[1] > stamps[0] &&
			bake.timed_samples[slot])
		{
			ms = (double)(stamps[1] - stamps[0]) * (double)xgpu_vulkan_rt_timestamp_period() * 1.0e-6;
			ms = ms * 1.0e6 / (double)bake.timed_samples[slot];
			bake.ms_per_million = bake.ms_per_million > 0.0 ? 0.7 * bake.ms_per_million + 0.3 * ms : ms;
		}
		bake.timed_serial[slot] = 0;
	}
}

/* whether a round ends at pass pass: the samples' eightieth, then each
round twice the last (8, 24, 56 and 120 of 640): the first bounce in a few
passes, the last round the most samples */
static int lt2_bake_round_end(uint32_t pass)
{
	uint32_t first = bake.samples / 80u ? bake.samples / 80u : 1u, k;

	for (k = 1; k <= 4; k++)
		if (pass == first * ((1u << k) - 1u) && pass < bake.samples)
			return 1;
	return 0;
}

static int lt2_bake_lights_bound(const struct xgpu_vulkan_lt2_frame *frame)
{
	const uint32_t *row = frame->common->lane[LT2_LANE_LIGHTS];

	return frame->lights || !(row[0] || row[1] || row[2]);
}

/* each structure triangle's near lamps made for the lamps and the lattice
as they are, where they are not yet (lt/lt2_bake_near.comp), before any
pass samples with them: FALSE not made (no pass this frame) */
static int lt2_bake_near(struct xgpu_vulkan_lt2_frame *frame)
{
	if (!lt2_bake_lights_bound(frame))
		return 0;
	if (bake.near_made == bake.near_wanted)
		return 1;
	/* Live wavefront PT allocates bake.lamps without the per-triangle
	LT2_BAKE_NEAR tail; grow on demand if Photo / Reference / megakernel
	mode ever requests per-triangle near lists. */
	if (bake.near_room < bake.triangles)
	{
		uint32_t room = bake.triangles + bake.triangles / 4u;
		uint32_t bytes = (LT2_BAKE_LAMP_WORDS + room * LT2_BAKE_NEAR) * (uint32_t)sizeof(uint32_t);
		struct xgpu_vulkan_buffer *lamps;

		if (!bake.lamps || !bake.lamps_bytes)
			return 0;
		xgpu_vulkan_buffer_async_hint(1);
		lamps = xgpu_vulkan_lt2_buffer(bytes);
		xgpu_vulkan_buffer_async_hint(0);
		if (!lamps)
			return 0;
		if (!xgpu_vulkan_lt2_copy(frame, bake.lamps, lamps, bake.lamps_bytes))
		{
			xgpu_vulkan_lt2_buffer_free(lamps);
			return 0;
		}
		xgpu_vulkan_lt2_buffer_free(bake.lamps);
		xgpu_vulkan_lt2_buffer_free(bake.lamps_shown);
		bake.lamps = lamps;
		bake.lamps_shown = NULL;
		bake.lamps_bytes = bytes;
		bake.shown_held = 0;
		bake.near_room = room;
		xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_STILL + 1, bake.lamps);
	}
	if (!lt2_bake_run(frame, "lt2_bake_near.comp", 0u, bake.triangles, 0u, 0u,
		LT2_WRITES_BUFFER(LT2_BUFFER_OWN_STILL + 1)))
		return 0;
	bake.near_made = bake.near_wanted;
	return 1;
}

/* this frame's slice of the bake: passes of one sample a texel, the
rounds' freezes at their starts, the smoothing at the end */
static void lt2_bake_slice(struct xgpu_vulkan_lt2_frame *frame)
{
	uint32_t work = bake.list_mode ? bake.list_count : bake.count;
	uint32_t budget, done = 0;
	int dispatches = 0, timed = lt2_bake_timing(), slot = bake.timed_slot;
	uint64_t nanoseconds;
	int measured;

	if (!lt2_bake_near(frame))
		return;
	/* (the slice from the GPU time it may take: its least budget, more
	where the frame (the backend's GPU time a frame, less the bake's own)
	leaves room under the frame's time; at the measured rate, the first
	slices at a guessed one) */
	if (timed)
		lt2_bake_timing_read();
	nanoseconds = xgpu_vulkan_gpu_nanoseconds(&measured);
	if (measured && bake.gpu_nanoseconds && nanoseconds > bake.gpu_nanoseconds)
		bake.frame_gpu_ms = (double)(nanoseconds - bake.gpu_nanoseconds) * 1.0e-6;
	bake.gpu_nanoseconds = measured ? nanoseconds : 0;
	if (bake.by_work)
		bake.slice = xgpu_vulkan_lt2_bake_holding() ? (float)LT2_BAKE_HOLD_SLICE_MOST : (float)bake.slice_most;
	else if (bake.ms_per_million > 0.0)
	{
		double own = bake.ms_per_million * bake.slice * 1.0e-6, room = bake.budget_ms;

		/* (the loading screen holding for it: its frames unseen, the
		bake takes the hold's time) */
		if (xgpu_vulkan_lt2_bake_holding())
			room = bake.hold_ms;
		else if (bake.frame_gpu_ms > 0.0)
		{
			double rest = bake.frame_gpu_ms - own, spare = (double)bake.frame_ms - rest;

			room = spare > room ? spare : room;
			room = room > LT2_BAKE_BUDGET_MOST_MS ? LT2_BAKE_BUDGET_MOST_MS : room;
		}
		bake.slice = (float)(room / bake.ms_per_million * 1.0e6);
	}
	/* (the most a frame: more while the loading screen holds, where a fast
	GPU's slice of the hold's time is past a played frame's most) */
	{
		float most = xgpu_vulkan_lt2_bake_holding() ? (float)LT2_BAKE_HOLD_SLICE_MOST : (float)bake.slice_most;

		bake.slice = bake.slice < (float)bake.slice_least ? (float)bake.slice_least : bake.slice > most ? most :
			bake.slice;
	}
	budget = (uint32_t)bake.slice;
	/* (a whole bake from nothing, nothing shown: its first pass in its first
	frame, whatever it costs, so the still image has every texel at once:
	once, at a level's or BSP's first frames, never a dark one) */
	if (!bake.shown && !bake.list_mode && bake.pass == 0)
		budget = work > budget ? work : budget;
	if (timed && !bake.timed_serial[slot])
		lt2_bake_stamp(slot, 0);
	else
		timed = 0;
	if (!bake.said_baking)
	{
		bake.said_baking = 1;
		host_logf(HOST_LOG_INFO, "vulkan: lt2 bake: %u texels%s, %u samples each, %u lamps, %u suns", work,
			bake.list_mode ? " (changed)" : "", bake.samples, bake.lamp_count, lamp_words[1]);
	}
	while (budget && bake.state == LT2_BAKE_BAKING && dispatches++ < LT2_BAKE_DISPATCHES)
	{
		uint32_t n;

		if (!bake.next)
		{
			if (bake.pass == bake.samples)
			{
				/* (the gather's means copied, then smoothed from the copy,
				then stitched, then the whole light frozen from it for a
				later bake of boxes to read: each step once, the next frame
				on from the one not done) */
				if (bake.end_step == 0 && lt2_bake_all(frame, "lt2_bake_freeze.comp", LT2_BAKE_KEEP | LT2_BAKE_GATHER))
					bake.end_step = 1;
				if (bake.end_step == 1 && lt2_bake_all(frame, "lt2_bake_smooth.comp", 0u))
					bake.end_step = 2;
				/* (then each layer stitched across the triangles' edges, its
				means copied into layer 5 and stitched from the copy, over
				every texel: a list's edges' neighbours are outside it; and
				the whole light frozen again over every texel, layer 5 having
				held the copies) */
				while (bake.end_step >= 2 && bake.end_step < 2 + 2 * LT2_BAKE_STITCH_LAYERS &&
					lt2_bake_every(frame, "lt2_bake_stitch.comp", 0u, (uint32_t)(bake.end_step - 2) / 2u |
						((bake.end_step - 2) % 2 ? LT2_BAKE_STITCH_JOIN : 0u)))
					bake.end_step++;
				if (bake.end_step == 2 + 2 * LT2_BAKE_STITCH_LAYERS &&
					lt2_bake_every(frame, "lt2_bake_freeze.comp", LT2_BAKE_KEEP, 0u))
					bake.end_step++;
				if (bake.end_step != 3 + 2 * LT2_BAKE_STITCH_LAYERS)
					break;
				bake.state = LT2_BAKE_WHOLE;
				bake.serial++;
				bake.save_pending = !bake.list_mode;
				bake.audit_pending = bake.audit_at && !bake.list_mode;
				bake.ready = 1;
				bake.list_mode = 0;
				host_logf(HOST_LOG_INFO, "vulkan: lt2 bake: whole (%u texels, %u samples each, %u lamps; %.3f ms of "
					"GPU time a million texel samples, about %.1f s in all)", work, bake.samples, bake.lamp_count,
					bake.ms_per_million, bake.ms_per_million * (double)work * (double)bake.samples * 1.0e-9);
				break;
			}
			/* (the rounds: four freezes, each round twice the last, each
			round's gather one bounce over the last's whole light; the
			first's reads none) */
			if (bake.pass && bake.frozen != bake.pass && lt2_bake_round_end(bake.pass))
			{
				if (!lt2_bake_all(frame, "lt2_bake_freeze.comp", 0u))
					break;
				bake.frozen = bake.pass;
			}
		}
		n = work - bake.next < budget ? work - bake.next : budget;
		if (!lt2_bake_run(frame, "lt2_bake.comp", bake.next, n, bake.list_mode ? LT2_BAKE_FROM_LIST : 0u,
			bake.list_mode ? 0u : bake.audit_at,
			LT2_WRITES_BUFFER(LT2_BUFFER_OWN_STILL)))
			break;
		budget -= n;
		done += n;
		bake.next += n;
		if (bake.next == work)
		{
			bake.next = 0;
			bake.pass++;
			if (!bake.list_mode)
				bake.shown = 1;
		}
	}
	if (timed)
	{
		lt2_bake_stamp(slot, 1);
		bake.timed_serial[slot] = xgpu_vulkan_serial();
		bake.timed_samples[slot] = done;
		bake.timed_slot = (slot + 1) % LT2_BAKE_TIMED;
	}
}

/* The per-texel irradiance buffers belong to hybrid lighting and bake diagnostics. */
static int lt2_bake_texel_buffers(uint32_t texels)
{
	struct xgpu_vulkan_buffer *working, *indices, *shown;
	uint32_t room, bytes, audit_at;

	if (bake.room >= texels && bake.texels && bake.list && bake.texels_shown)
		return 1;
	/* Release a smaller lattice before growing; both sets need not fit
	in VRAM at once. Invalidate the solve even if only part of the next
	allocation succeeds and a later frame comes back to this BSP. */
	xgpu_vulkan_lt2_buffer_free(bake.texels);
	xgpu_vulkan_lt2_buffer_free(bake.list);
	xgpu_vulkan_lt2_buffer_free(bake.texels_shown);
	bake.texels = bake.list = bake.texels_shown = NULL;
	bake.shown_held = bake.shown = bake.ready = 0;
	bake.room = 0;
	bake.state = LT2_BAKE_NONE;
	room = texels + texels / 4u;
	room = room < bake.texels_most ? room : bake.texels_most;
	room = room > texels ? room : texels;
	bytes = (room + lt2_bake_alpha_texels(room)) * LT2_BAKE_TEXEL_BYTES;
	/* The optional audit starts after the alpha scratch and uses four words per texel. */
	audit_at = bake.audit_dir[0] ? bytes / sizeof(uint32_t) : 0u;
	working = xgpu_vulkan_lt2_buffer(bytes + (audit_at ? room * 16u : 0u));
	indices = working ? xgpu_vulkan_lt2_buffer(room * (uint32_t)sizeof(uint32_t)) : NULL;
	shown = indices ? xgpu_vulkan_lt2_buffer(bytes) : NULL;
	if (!shown)
	{
		xgpu_vulkan_lt2_buffer_free(indices);
		xgpu_vulkan_lt2_buffer_free(working);
		return 0;
	}
	bake.texels = working;
	bake.list = indices;
	bake.texels_shown = shown;
	bake.room = room;
	bake.texels_bytes = bytes;
	bake.audit_at = audit_at;
	return 1;
}

/* the suns apart (lt/lt2_still.glsl's "the sun apart"): once a whole bake is
there, made or read, Classic's light other than the sun's against the
bake's, lt/lt2_bake_alpha.comp's alpha and alpha_lo, in the scratch past
its texels; the still image takes the suns apart from the next frame */
static void lt2_bake_alpha(struct xgpu_vulkan_lt2_frame *frame)
{
	if (!bake.anchor_on || bake.state != LT2_BAKE_WHOLE || bake.list_mode ||
		(bake.alpha_made && bake.alpha_serial == bake.serial))
		return;
	/* (after the glows' shares, where they are apart: alpha is of the
	bake's light as the anchor then takes it) */
	if (bake.remaster && !(bake.power_made && bake.power_serial == bake.serial))
		return;
	if (lt2_bake_run(frame, "lt2_bake_alpha.comp", 0u, lt2_bake_alpha_words(bake.count), 0u, 0u,
			LT2_WRITES_BUFFER(LT2_BUFFER_OWN_STILL)) &&
		lt2_bake_run(frame, "lt2_bake_alpha.comp", 0u, bake.count, 0u, 3u, LT2_WRITES_BUFFER(LT2_BUFFER_OWN_STILL)) &&
		lt2_bake_run(frame, "lt2_bake_alpha.comp", 0u, bake.count, 0u, 1u, LT2_WRITES_BUFFER(LT2_BUFFER_OWN_STILL)) &&
		lt2_bake_run(frame, "lt2_bake_alpha.comp", 0u, 1u, 0u, 2u, LT2_WRITES_BUFFER(LT2_BUFFER_OWN_STILL)))
	{
		bake.alpha_serial = bake.serial;
		bake.alpha_made = 1;
	}
}

/* the lamps apart (lt/lt2_still.glsl's "the lamps apart": the glows'):
once a whole bake is there, made or read, each texel's share of its lamps'
light that is the glows' (lt/lt2_bake_power.comp, a slice a frame); the
still image takes them apart once it is made, the frame after. With the
Remaster's terms off the bake holds no glow: none apart, no pass */
static void lt2_bake_power(struct xgpu_vulkan_lt2_frame *frame)
{
	uint32_t n;

	if (!bake.anchor_on || !bake.remaster || bake.state != LT2_BAKE_WHOLE || bake.list_mode ||
		(bake.power_made && bake.power_serial == bake.serial))
		return;
	if (bake.power_serial != bake.serial)
	{
		bake.power_serial = bake.serial;
		bake.power_made = 0;
		bake.power_next = 0;
	}
	/* (its samples draw from the triangles' near lamps: made first where a
	bake read from its file has none yet) */
	if (!lt2_bake_near(frame))
		return;
	n = bake.count - bake.power_next < LT2_BAKE_POWER_SLICE ? bake.count - bake.power_next : LT2_BAKE_POWER_SLICE;
	if (n && !lt2_bake_run(frame, "lt2_bake_power.comp", bake.power_next, n, 0u, 3u,
		LT2_WRITES_BUFFER(LT2_BUFFER_OWN_STILL)))
		return;
	bake.power_next += n;
	if (bake.power_next < bake.count)
		return;
	bake.power_made = 1;
	host_logf(HOST_LOG_INFO, "vulkan: lt2 still: the glows' light apart from the anchor (%u lamps, %u texels)",
		bake.lamp_count, bake.count);
}

void xgpu_vulkan_lt2_still_draw(struct xgpu_vulkan_lt2_frame *frame, int draw_images)
{
	uint32_t groups[3];
	int written[3] = { LT2_IMAGE_STILL, LT2_IMAGE_STILL_DIRECTION, LT2_IMAGE_STILL_ANCHOR };

	if (bake.sources_only)
		return;
	if (bake.present && bake.texels && bake.lamps && bake.list)
	{
		const float (*boxes)[2][3] = NULL;
		int changed = xgpu_vulkan_lt2_lights_changed(&boxes);

		/* (the bake's own work on the bake under way's buffers) */
		lt2_bake_bind(frame, 1);

		/* (what lane D's lights' changes reach this frame: baked again
		once the bake is whole, lt2_bake_boxes) */
		if (changed > 0 && boxes)
			xgpu_vulkan_lt2_bake_changed(boxes, changed);
		/* (a file read beside the bake: its texels unpacked from the
		upload over the bake under way, then its whole light frozen from
		them, below; its still set the one compared with the scene's) */
		if (bake.loading == 2)
		{
			xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_OWN_STILL, bake.load_image);
			if (lt2_bake_run(frame, "lt2_bake_unpack.comp", 0u, bake.count, 0u, LT2_BAKE_PACK_WIDTH,
				LT2_WRITES_BUFFER(LT2_BUFFER_OWN_STILL)))
			{
				host_logf(HOST_LOG_INFO, "vulkan: lt2 bake: %u texels read from %s", bake.count, loader.path);
				bake.refreeze = 1;
				bake.state = LT2_BAKE_WHOLE;
				bake.serial++;
				bake.ready = bake.shown = 1;
				bake.save_pending = bake.seed = 0;
				bake.list_mode = 0;
				memcpy(file_set, read_set, sizeof(read_set[0]) * read_set_count);
				file_set_count = read_set_count;
				file_set_made = bake.made;
				bake.differ = 1;
			}
			xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_OWN_STILL, NULL);
			xgpu_vulkan_lt2_image_free(bake.load_image);
			bake.load_image = NULL;
			bake.loading = 0;
		}
		if (bake.state == LT2_BAKE_WHOLE && bake.refreeze && !bake.list_mode &&
			lt2_bake_all(frame, "lt2_bake_freeze.comp", LT2_BAKE_KEEP))
			bake.refreeze = 0;
		if (bake.state == LT2_BAKE_STARTING)
			lt2_bake_empty(frame);
		if (bake.state == LT2_BAKE_BAKING)
			lt2_bake_slice(frame);
		if (bake.state == LT2_BAKE_WHOLE && bake.save_pending)
			lt2_bake_save(frame);
		if (bake.state == LT2_BAKE_WHOLE && bake.audit_pending)
			lt2_bake_audit_dump(frame);
		/* (the glows measured, at the draw: lt2_bake_glows) */
		lt2_bake_glows(frame);
		lt2_bake_object_glows(frame);
		if (!bake.refreeze)
		{
			lt2_bake_power(frame);
			lt2_bake_alpha(frame);
		}
		lt2_bake_show(frame);
		lt2_bake_bind(frame, 0);
	}

	/* PT samples the emitter table and traces its own lighting. Its replay
	mask can still read the per-pixel bake coverage. */
	if (!draw_images || xgpu_vulkan_lt2_bake_holding())
		return;
	bake.still = xgpu_vulkan_lt2_image(bake.still, XGPU_VULKAN_FORMAT_RGBA16F, frame->width, frame->height);
	bake.direction = xgpu_vulkan_lt2_image(bake.direction, XGPU_VULKAN_FORMAT_RGBA16F, frame->width, frame->height);
	bake.anchor = xgpu_vulkan_lt2_image(bake.anchor, XGPU_VULKAN_FORMAT_RGBA16F, frame->width, frame->height);
	if (!bake.still || !bake.direction || !bake.anchor)
		return;
	xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_STILL, bake.still);
	xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_STILL_DIRECTION, bake.direction);
	xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_STILL_ANCHOR, bake.anchor);
	groups[0] = (uint32_t)(frame->rectangle[2] - frame->rectangle[0] + 7) / 8;
	groups[1] = (uint32_t)(frame->rectangle[3] - frame->rectangle[1] + 7) / 8;
	groups[2] = 1;
	if (xgpu_vulkan_lt2_dispatch(frame, "lt2_still.comp", groups, NULL, 0, written, 3))
		frame->still = bake.still;
}
