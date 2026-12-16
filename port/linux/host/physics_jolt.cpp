/*
PHYSICS_JOLT.CPP

physics_jolt.h's C face on Jolt Physics 5.5.0 (port/third_party/jolt, MIT,
its LICENSE beside it). Three layers: the level (static), what moves in it
(kinematic: a vehicle's hull, a machine's parts, put where the game has
them), and the ragdolls' parts, which meet all three. Nothing else is in the
world, and nothing in it reaches the game: it is only the picture.

Jolt's memory goes through counting hooks (physics_jolt_get_stats); its jobs
run on a compact JobSystemWithBarrier worker pool (falling back to single-
threaded barrier execution on low-core machines).

In GOAT H1 it is the 64-bit host's (the guest reaches it through
port/linux/src/jolt_host.h and host_jolt.c), not the game's: taken from
Chupathingy (github.com/ChupathingyCE/chupathingyce,
port/linux/game/physics_jolt.cpp as of 5df89f01d, with 3fd8c93bb, 0124f2979
and 9a42f9c3f), under its licence, GPL-3.0-or-later; changed only to include
physics_jolt.h from port/linux/game and to log through the host.

SPDX-FileCopyrightText: 2026 BirchWoodGod
SPDX-FileCopyrightText: 2026 The Chupathingy contributors
SPDX-License-Identifier: GPL-3.0-or-later
*/

#include <Jolt/Jolt.h>
#include <Jolt/RegisterTypes.h>
#include <Jolt/Core/Factory.h>
#include <Jolt/Core/FixedSizeFreeList.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Core/JobSystemWithBarrier.h>
#include <Jolt/Core/Semaphore.h>
#include <Jolt/Physics/PhysicsSettings.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Collision/Shape/StaticCompoundShape.h>
#include <Jolt/Physics/Collision/ContactListener.h>
#include <Jolt/Physics/Collision/GroupFilterTable.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Constraints/HingeConstraint.h>
#include <Jolt/Physics/Constraints/SixDOFConstraint.h>
#include <Jolt/Physics/Ragdoll/Ragdoll.h>
#include <Jolt/Skeleton/Skeleton.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <new>
#include <thread>
#include <vector>

#include "../game/physics_jolt.h"

/* (the host's log: host_jolt.c) */
extern "C" void jolt_host_log(const char *format, ...);
#define platform_log jolt_host_log

using namespace JPH;

namespace
{

/* ---------- memory: counted (the block's size in a header before it) */

struct counters
{
	std::atomic<unsigned int> now{0}, peak{0}, allocations{0};
} memory;

const size_t HEADER = 16;

void note(long delta)
{
	unsigned int current = memory.now.fetch_add((unsigned int)delta, std::memory_order_relaxed) + (unsigned int)delta;
	unsigned int prev = memory.peak.load(std::memory_order_relaxed);
	while (current > prev && !memory.peak.compare_exchange_weak(prev, current, std::memory_order_relaxed))
	{
	}
	if (delta > 0)
		memory.allocations.fetch_add(1, std::memory_order_relaxed);
}

/* whether the C heap has bytes free in one piece now (taken and given back):
a 32-bit process's address space can run short (the game's windows, the
graphics driver's mappings), and Jolt does not check what it is given, so
a world or a ragdoll is made only with room to spare */
bool room_for(size_t bytes)
{
	/* (a 64-bit host has terabytes of virtual address space: probing with a
	multi-megabyte malloc/free on every ragdoll spawn only triggers mmap/munmap
	and TLB shootdowns) */
	if (sizeof(void *) >= 8)
		return true;
	void *probe = std::malloc(bytes);

	if (!probe)
		return false;
	std::free(probe);
	return true;
}

/* the room asked for before a world (its system, the level's mesh being
made, the step's memory) and before a ragdoll */
const size_t WORLD_ROOM = 32 * 1024 * 1024;
const size_t RAGDOLL_ROOM = 4 * 1024 * 1024;

/* the reserve: what an allocation the C heap refuses all the same is given
(Jolt does not check for a null, so it is never handed one). Taken when a
world is made, given back when nothing in it is used any more. From the
first refusal on, physics_jolt_out_of_memory says so: the ragdolls let every
body go and the world goes, all in the same tick (ragdolls.c). A mesh being
made stops at its next piece; the reserve holds the rest of what a step or
a ragdoll asks. Only an allocation the reserve has no room for either still
stops the game. */
const size_t RESERVE_SIZE = 2 * 1024 * 1024;
const size_t RESERVE_ALIGNMENT = 16;

std::mutex reserve_mutex;

struct reserve_state
{
	unsigned char *block;
	size_t used;
	/* (the reserve's allocations not yet freed: it starts again empty at 0) */
	unsigned int live;
	std::atomic<bool> out_of_memory{false};
	/* (the tests: the allocation this many from now refused, as the C heap
	would refuse it, and every one after it until the world goes; 0 none) */
	std::atomic<unsigned int> refuse_after{0};
	std::atomic<bool> refusing{false};
} reserve;

bool reserve_owns(void const *block)
{
	return reserve.block && (unsigned char const *)block >= reserve.block &&
		(unsigned char const *)block < reserve.block + RESERVE_SIZE;
}

/* the reserve given back when nothing in it is used */
void reserve_release(void)
{
	std::lock_guard<std::mutex> lock(reserve_mutex);
	if (reserve.block && !reserve.live)
	{
		std::free(reserve.block);
		reserve.block = nullptr;
		reserve.used = 0;
	}
}

void *raw_allocate(size_t bytes)
{
	void *block = nullptr;
	bool should_malloc = true;

	if (reserve.refusing.load(std::memory_order_relaxed))
		should_malloc = false;
	else if (reserve.refuse_after.load(std::memory_order_relaxed) != 0)
	{
		std::lock_guard<std::mutex> lock(reserve_mutex);
		unsigned int pending = reserve.refuse_after.load(std::memory_order_relaxed);
		if (pending != 0)
		{
			pending--;
			reserve.refuse_after.store(pending, std::memory_order_relaxed);
			if (pending == 0)
				reserve.refusing.store(true, std::memory_order_relaxed);
		}
		if (reserve.refusing.load(std::memory_order_relaxed))
			should_malloc = false;
	}
	if (should_malloc)
		block = std::malloc(bytes);
	if (block)
		return block;
	std::lock_guard<std::mutex> lock(reserve_mutex);
	if (!reserve.out_of_memory.load(std::memory_order_relaxed))
		platform_log("jolt: no memory for %lu bytes: the ragdolls stop", (unsigned long)bytes);
	reserve.out_of_memory.store(true, std::memory_order_relaxed);
	size_t start = (reserve.used + RESERVE_ALIGNMENT - 1) & ~(RESERVE_ALIGNMENT - 1);
	if (!reserve.block || bytes > RESERVE_SIZE - start)
	{
		platform_log("jolt: no memory for %lu bytes, and the reserve has no room either: the game stops here",
			(unsigned long)bytes);
		std::abort();
	}
	reserve.used = start + bytes;
	reserve.live++;
	return reserve.block + start;
}

void raw_free(void *block)
{
	if (!reserve_owns(block))
	{
		std::free(block);
		return;
	}
	std::lock_guard<std::mutex> lock(reserve_mutex);
	if (reserve.live && !--reserve.live)
		reserve.used = 0;
}

void *counted_allocate(size_t size)
{
	unsigned char *block = (unsigned char *)raw_allocate(size + HEADER);

	*(size_t *)block = size;
	note((long)size);
	return block + HEADER;
}

void counted_free(void *pointer)
{
	if (!pointer)
		return;
	unsigned char *block = (unsigned char *)pointer - HEADER;
	note(-(long)*(size_t *)block);
	raw_free(block);
}

void *counted_reallocate(void *pointer, size_t old_size, size_t new_size)
{
	void *result = counted_allocate(new_size);

	if (pointer)
		std::memcpy(result, pointer, old_size < new_size ? old_size : new_size);
	counted_free(pointer);
	return result;
}

/* (aligned: the block's start and size kept just before the aligned
pointer) */
void *counted_aligned_allocate(size_t size, size_t alignment)
{
	if (alignment < sizeof(void *) * 2)
		alignment = sizeof(void *) * 2;
	unsigned char *block = (unsigned char *)raw_allocate(size + alignment + 2 * sizeof(void *));
	uintptr_t aligned = ((uintptr_t)block + 2 * sizeof(void *) + alignment - 1) & ~(uintptr_t)(alignment - 1);

	((void **)aligned)[-1] = block;
	((size_t *)aligned)[-2] = size;
	note((long)size);
	return (void *)aligned;
}

void counted_aligned_free(void *pointer)
{
	if (!pointer)
		return;
	note(-(long)((size_t *)pointer)[-2]);
	raw_free(((void **)pointer)[-1]);
}

/* ---------- layers */

namespace layers
{
	const ObjectLayer STATIC = 0;
	const ObjectLayer MOVING = 1;
	const ObjectLayer PART = 2;
	const uint COUNT = 3;
}

namespace broad
{
	const BroadPhaseLayer STATIC(0);
	const BroadPhaseLayer MOVING(1);
	const uint COUNT = 2;
}

class layer_interface final : public BroadPhaseLayerInterface
{
public:
	uint GetNumBroadPhaseLayers() const override { return broad::COUNT; }
	BroadPhaseLayer GetBroadPhaseLayer(ObjectLayer layer) const override
	{
		return layer == layers::STATIC ? broad::STATIC : broad::MOVING;
	}
#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
	const char *GetBroadPhaseLayerName(BroadPhaseLayer layer) const override { return "layer"; }
#endif
};

class object_vs_broad final : public ObjectVsBroadPhaseLayerFilter
{
public:
	bool ShouldCollide(ObjectLayer layer, BroadPhaseLayer broad_layer) const override
	{
		/* (a part meets everything; the level and what moves in it, only
		the parts) */
		return layer == layers::PART || broad_layer == broad::MOVING;
	}
};

class object_vs_object final : public ObjectLayerPairFilter
{
public:
	bool ShouldCollide(ObjectLayer a, ObjectLayer b) const override
	{
		return a == layers::PART || b == layers::PART;
	}
};

/* (a part against the level: its own friction with the level's, the square
root of the product, and no bounce) */
const float LEVEL_FRICTION = 0.6f;
/* a vehicle's hull's own friction (physics_jolt_add_moving_hull) */
const float VEHICLE_HULL_FRICTION = 0.05f;

class contacts final : public ContactListener
{
	static void level(const Body &a, const Body &b, ContactSettings &settings)
	{
		if (a.GetObjectLayer() == layers::STATIC || b.GetObjectLayer() == layers::STATIC)
		{
			const Body &part = a.GetObjectLayer() == layers::PART ? a : b;

			settings.mCombinedFriction = std::sqrt(part.GetFriction() * LEVEL_FRICTION);
			settings.mCombinedRestitution = 0.f;
		}
	}
public:
	void OnContactAdded(const Body &a, const Body &b, const ContactManifold &, ContactSettings &settings) override
	{
		level(a, b, settings);
	}
	void OnContactPersisted(const Body &a, const Body &b, const ContactManifold &, ContactSettings &settings) override
	{
		level(a, b, settings);
	}
};

/* (physics_jolt_add_mesh) cached static level meshes for the current map (up to
16 BSPs so switching back and forth between BSPs is 0 ms); physics_jolt_forget_meshes
lets them go on map unload */
const int LEVEL_CACHE_SIZE = 16;

struct level_cache_entry
{
	unsigned long long key = 0;
	unsigned long long stamp = 0;
	ShapeRefC shape;
};

level_cache_entry level_cache[LEVEL_CACHE_SIZE];
unsigned long long level_cache_stamp = 0;

ShapeRefC level_cache_find(unsigned long long key)
{
	for (int i = 0; i < LEVEL_CACHE_SIZE; i++)
	{
		if (level_cache[i].shape && level_cache[i].key == key)
		{
			level_cache[i].stamp = ++level_cache_stamp;
			return level_cache[i].shape;
		}
	}
	return nullptr;
}

void level_cache_store(unsigned long long key, ShapeRefC const &shape)
{
	if (!shape || reserve.out_of_memory.load(std::memory_order_relaxed))
		return;
	int chosen = 0;
	for (int i = 0; i < LEVEL_CACHE_SIZE; i++)
	{
		if (level_cache[i].shape && level_cache[i].key == key)
		{
			level_cache[i].shape = shape;
			level_cache[i].stamp = ++level_cache_stamp;
			return;
		}
		if (!level_cache[i].shape)
		{
			chosen = i;
			break;
		}
		if (level_cache[i].stamp < level_cache[chosen].stamp)
			chosen = i;
	}
	level_cache[chosen].key = key;
	level_cache[chosen].shape = shape;
	level_cache[chosen].stamp = ++level_cache_stamp;
}

void level_cache_clear(void)
{
	for (int i = 0; i < LEVEL_CACHE_SIZE; i++)
	{
		level_cache[i].shape = nullptr;
		level_cache[i].key = 0;
		level_cache[i].stamp = 0;
	}
}

void trace(const char *format, ...);

/* (cached convex hulls for ragdoll limbs and vehicles: avoids rebuilding
identical Jolt ConvexHullShape geometry on every death or vehicle spawn) */
const int HULL_CACHE_SIZE = 128;

struct hull_cache_entry
{
	unsigned long long key1, key2;
	int point_count;
	float convex_radius;
	ShapeRefC shape;
};

hull_cache_entry hull_cache[HULL_CACHE_SIZE];

void hull_key(float const *points, int point_count, float convex_radius, unsigned long long &key1,
	unsigned long long &key2)
{
	uint32 radius_word = 0;

	std::memcpy(&radius_word, &convex_radius, 4);
	key1 = 1469598103934665603ULL ^ ((unsigned long long)point_count << 32) ^ radius_word;
	key2 = 0x9e3779b97f4a7c15ULL ^ ((unsigned long long)radius_word << 17) ^ (unsigned)point_count;
	for (int k = 0; k < 3 * point_count; k++)
	{
		uint32 word = 0;

		std::memcpy(&word, &points[k], 4);
		/* (normalize -0.0f to +0.0f) */
		if (word == 0x80000000U)
			word = 0;
		key1 = (key1 ^ word) * 1099511628211ULL;
		key2 = ((key2 << 7) ^ (key2 >> 3) ^ word) * 0xbf58476d1ce4e5b9ULL;
	}
}

void hull_cache_clear(void)
{
	for (int i = 0; i < HULL_CACHE_SIZE; i++)
	{
		hull_cache[i].shape = nullptr;
		hull_cache[i].key1 = hull_cache[i].key2 = 0;
		hull_cache[i].point_count = 0;
		hull_cache[i].convex_radius = 0.f;
	}
}

ShapeRefC cached_hull_shape(float const *points, int point_count, float convex_radius, char const *label)
{
	unsigned long long key1 = 0, key2 = 0;

	hull_key(points, point_count, convex_radius, key1, key2);
	int slot = (int)(key1 & (HULL_CACHE_SIZE - 1));
	hull_cache_entry &entry = hull_cache[slot];
	if (entry.shape && entry.key1 == key1 && entry.key2 == key2 &&
		entry.point_count == point_count && entry.convex_radius == convex_radius)
	{
		return entry.shape;
	}
	Array<Vec3> hull_points;
	hull_points.reserve((size_t)point_count);
	for (int index = 0; index < point_count; index++)
		hull_points.push_back(Vec3(points[3 * index], points[3 * index + 1], points[3 * index + 2]));
	ConvexHullShapeSettings settings(hull_points, convex_radius);
	Shape::ShapeResult result = settings.Create();
	if (result.HasError())
	{
		trace("%s: %s", label, result.GetError().c_str());
		return nullptr;
	}
	ShapeRefC shape = result.Get();
	if (!reserve.out_of_memory.load(std::memory_order_relaxed))
	{
		entry.key1 = key1;
		entry.key2 = key2;
		entry.point_count = point_count;
		entry.convex_radius = convex_radius;
		entry.shape = shape;
	}
	return shape;
}

unsigned long long mesh_key(float const *vertices, int vertex_count, int const *triangles, int triangle_count)
{
	unsigned long long key = 1469598103934665603ULL ^ ((unsigned long long)vertex_count << 32) ^ (unsigned)triangle_count;
	uint32 word;

	for (int k = 0; k < 3 * vertex_count; k++)
	{
		std::memcpy(&word, &vertices[k], 4);
		key = (key ^ word) * 1099511628211ULL;
	}
	for (int k = 0; k < 3 * triangle_count; k++)
		key = (key ^ (uint32)triangles[k]) * 1099511628211ULL;
	return key;
}

/* a large mesh is made in spatial pieces of at most this many triangles,
under one static compound: Jolt's build of a mesh holds some 250 bytes a
triangle at once, a campaign level's 80,000 triangles 20 MB in one piece */
const int MESH_PIECE_TRIANGLES = 4096;
/* level meshes with at least this many triangles are cached per-BSP and built
asynchronously off the game thread when no ragdoll is currently active */
const int ASYNC_MESH_MIN_TRIANGLES = 1024;

/* the step's temporary memory: a fixed 1 MB (a dozen ragdolls in a level use
a few hundred KB), and past it, should a step need more, its own blocks */
class step_temporary final : public TempAllocator
{
public:
	JPH_OVERRIDE_NEW_DELETE

	explicit step_temporary(uint size) : primary(size) {}

	void *Allocate(uint size) override
	{
		if (size == 0)
			return nullptr;
		if (primary.CanAllocate(size))
			return primary.Allocate(size);
		return AlignedAllocate(size, JPH_RVECTOR_ALIGNMENT);
	}

	void Free(void *address, uint size) override
	{
		if (!address)
			return;
		if (primary.OwnsMemory(address))
			primary.Free(address, size);
		else
			AlignedFree(address);
	}

private:
	TempAllocatorImpl primary;
};

int choose_worker_threads(void)
{
	unsigned int hw = std::thread::hardware_concurrency();

	if (hw < 4)
		return 0;
	int workers = (int)(hw / 4);
	if (workers < 1)
		workers = 1;
	if (workers > 2)
		workers = 2;
	return workers;
}

/* compact worker pool on JobSystemWithBarrier + Semaphore (both already built
into the host; does not need JobSystemThreadPool.cpp) */
class ragdoll_job_pool final : public JobSystemWithBarrier
{
public:
	JPH_OVERRIDE_NEW_DELETE

	ragdoll_job_pool(uint max_jobs, uint max_barriers, int num_threads)
	{
		JobSystemWithBarrier::Init(max_barriers);
		mJobs.Init(max_jobs, max_jobs);
		for (std::atomic<Job *> &slot : mQueue)
			slot.store(nullptr, std::memory_order_relaxed);
		start_threads(num_threads);
	}

	~ragdoll_job_pool() override
	{
		stop_threads();
	}

	int GetMaxConcurrency() const override
	{
		return (int)mThreads.size() + 1;
	}

	JobHandle CreateJob(const char *name, ColorArg color, const JobFunction &function,
		uint32 num_dependencies = 0) override
	{
		uint32 index;
		for (;;)
		{
			index = mJobs.ConstructObject(name, color, this, function, num_dependencies);
			if (index != AvailableJobs::cInvalidObjectIndex)
				break;
			std::this_thread::sleep_for(std::chrono::microseconds(100));
		}
		Job *job = &mJobs.Get(index);
		JobHandle handle(job);
		if (num_dependencies == 0)
			QueueJob(job);
		return handle;
	}

protected:
	void QueueJob(Job *job) override
	{
		if (mThreads.empty())
			return;
		queue_job_internal(job);
		mSemaphore.Release();
	}

	void QueueJobs(Job **jobs, uint num_jobs) override
	{
		if (mThreads.empty() || num_jobs == 0)
			return;
		for (uint i = 0; i < num_jobs; i++)
			queue_job_internal(jobs[i]);
		mSemaphore.Release(std::min(num_jobs, (uint)mThreads.size()));
	}

	void FreeJob(Job *job) override
	{
		mJobs.DestructObject(job);
	}

private:
	void start_threads(int num_threads)
	{
		if (num_threads <= 0)
			return;
		mQuit.store(false, std::memory_order_relaxed);
		mHeads = reinterpret_cast<std::atomic<uint> *>(Allocate(sizeof(std::atomic<uint>) * (size_t)num_threads));
		for (int i = 0; i < num_threads; i++)
			new (&mHeads[i]) std::atomic<uint>(0);
		mThreads.reserve((size_t)num_threads);
		for (int i = 0; i < num_threads; i++)
			mThreads.emplace_back([this, i] { thread_main(i); });
	}

	void stop_threads(void)
	{
		if (mThreads.empty())
			return;
		mQuit.store(true, std::memory_order_release);
		mSemaphore.Release((uint)mThreads.size());
		for (std::thread &t : mThreads)
			if (t.joinable())
				t.join();
		mThreads.clear();
		for (std::atomic<Job *> &slot : mQueue)
		{
			Job *job_ptr = slot.exchange(nullptr, std::memory_order_acq_rel);
			if (job_ptr != nullptr)
			{
				job_ptr->Execute();
				job_ptr->Release();
			}
		}
		Free(mHeads);
		mHeads = nullptr;
		mTail.store(0, std::memory_order_relaxed);
	}

	uint get_head(void) const
	{
		uint head = mTail.load(std::memory_order_acquire);
		for (size_t i = 0; i < mThreads.size(); i++)
			head = std::min(head, mHeads[i].load(std::memory_order_acquire));
		return head;
	}

	void queue_job_internal(Job *job)
	{
		job->AddRef();
		uint head = get_head();
		for (;;)
		{
			uint old_value = mTail.load(std::memory_order_acquire);
			if (old_value - head >= cQueueLength)
			{
				head = get_head();
				old_value = mTail.load(std::memory_order_acquire);
				if (old_value - head >= cQueueLength)
				{
					mSemaphore.Release((uint)mThreads.size());
					std::this_thread::sleep_for(std::chrono::microseconds(100));
					continue;
				}
			}
			Job *expected = nullptr;
			bool ok = mQueue[old_value & (cQueueLength - 1)].compare_exchange_strong(expected, job);
			mTail.compare_exchange_strong(old_value, old_value + 1);
			if (ok)
				break;
		}
	}

	void thread_main(int thread_index)
	{
		std::atomic<uint> &head = mHeads[thread_index];
		while (!mQuit.load(std::memory_order_acquire))
		{
			mSemaphore.Acquire();
			while (head.load(std::memory_order_relaxed) != mTail.load(std::memory_order_acquire))
			{
				uint h = head.load(std::memory_order_relaxed);
				std::atomic<Job *> &slot = mQueue[h & (cQueueLength - 1)];
				if (slot.load(std::memory_order_acquire) != nullptr)
				{
					Job *job_ptr = slot.exchange(nullptr, std::memory_order_acq_rel);
					if (job_ptr != nullptr)
					{
						job_ptr->Execute();
						job_ptr->Release();
					}
				}
				head.store(h + 1, std::memory_order_release);
			}
		}
	}

	using AvailableJobs = FixedSizeFreeList<Job>;
	AvailableJobs mJobs;
	Array<std::thread> mThreads;
	static constexpr uint32 cQueueLength = 1024;
	std::atomic<Job *> mQueue[cQueueLength];
	std::atomic<uint> *mHeads = nullptr;
	alignas(JPH_CACHE_LINE_SIZE) std::atomic<uint> mTail { 0 };
	Semaphore mSemaphore;
	std::atomic<bool> mQuit { false };
};

struct world
{
	contacts contact_listener;
	Array<Ref<Ragdoll>> ragdolls;
	unsigned int ragdoll_groups = 0;
	layer_interface layer_map;
	object_vs_broad broad_filter;
	object_vs_object pair_filter;
	PhysicsSystem system;
	step_temporary temporary { 3 * 1024 * 1024 };
	ragdoll_job_pool jobs { cMaxPhysicsJobs, cMaxPhysicsBarriers, choose_worker_threads() };
	Array<BodyID> bodies;
	Array<bool> added;
	Array<int> free_bodies;
	unsigned long long step_us = 0;
	unsigned int steps = 0;
};

world *the_world = nullptr;
unsigned int world_generation = 0;
bool registered = false;

inline Vec3 vec(float const *v) { return Vec3(v[0], v[1], v[2]); }
inline Quat quat(float const *q) { return Quat(q[0], q[1], q[2], q[3]).Normalized(); }

BodyID body_id(int body)
{
	if (!the_world || body < 0 || body >= (int)the_world->bodies.size())
		return BodyID();
	return the_world->bodies[body];
}

int keep(BodyID id, bool added)
{
	if (!the_world->free_bodies.empty())
	{
		int slot = the_world->free_bodies.back();
		the_world->free_bodies.pop_back();
		the_world->bodies[slot] = id;
		the_world->added[slot] = added;
		return slot;
	}
	the_world->bodies.push_back(id);
	the_world->added.push_back(added);
	return (int)the_world->bodies.size() - 1;
}

Ragdoll *ragdoll_get(int ragdoll)
{
	if (!the_world || ragdoll < 0 || ragdoll >= (int)the_world->ragdolls.size())
		return nullptr;
	return the_world->ragdolls[ragdoll];
}

void trace(const char *format, ...)
{
	char line[512];
	va_list arguments;

	va_start(arguments, format);
	vsnprintf(line, sizeof(line), format, arguments);
	va_end(arguments);
	platform_log("jolt: %s", line);
}

/* a mesh's triangles ordered into pieces of at most MESH_PIECE_TRIANGLES,
each split at the median of its triangles' centres along its longest side */
void mesh_pieces(float const *vertices, int const *triangles, int triangle_count, Array<int> &order,
	Array<std::pair<int, int>> &pieces)
{
	Array<std::pair<int, int>> stack;

	order.resize((size_t)triangle_count);
	for (int index = 0; index < triangle_count; index++)
		order[(size_t)index] = index;
	stack.push_back(std::make_pair(0, triangle_count));
	while (!stack.empty())
	{
		std::pair<int, int> range = stack.back();
		stack.pop_back();
		if (range.second - range.first <= MESH_PIECE_TRIANGLES)
		{
			pieces.push_back(range);
			continue;
		}
		float low[3] = { 1e30f, 1e30f, 1e30f }, high[3] = { -1e30f, -1e30f, -1e30f };
		for (int k = range.first; k < range.second; k++)
		{
			int const *t = &triangles[3 * order[(size_t)k]];
			for (int axis = 0; axis < 3; axis++)
			{
				float centre = vertices[3 * t[0] + axis] + vertices[3 * t[1] + axis] + vertices[3 * t[2] + axis];
				low[axis] = std::min(low[axis], centre);
				high[axis] = std::max(high[axis], centre);
			}
		}
		int axis = 0;
		for (int a = 1; a < 3; a++)
		{
			if (high[a] - low[a] > high[axis] - low[axis])
				axis = a;
		}
		int middle = range.first + (range.second - range.first) / 2;
		std::nth_element(order.begin() + range.first, order.begin() + middle, order.begin() + range.second,
			[&](int a, int b)
			{
				int const *ta = &triangles[3 * a], *tb = &triangles[3 * b];
				float ca = vertices[3 * ta[0] + axis] + vertices[3 * ta[1] + axis] + vertices[3 * ta[2] + axis];
				float cb = vertices[3 * tb[0] + axis] + vertices[3 * tb[1] + axis] + vertices[3 * tb[2] + axis];
				return ca < cb || (ca == cb && a < b);
			});
		stack.push_back(std::make_pair(middle, range.second));
		stack.push_back(std::make_pair(range.first, middle));
	}
}

/* a triangle mesh's shape, in pieces when it is large; null: none.
cancel != nullptr when invoked on the background mesh-builder thread (checks
cancellation between pieces and avoids logging off the game thread). */
ShapeRefC mesh_shape(float const *vertices, int vertex_count, int const *triangles, int triangle_count,
	std::atomic<bool> const *cancel = nullptr)
{
	Array<int> order;
	Array<std::pair<int, int>> pieces;
	Array<int> remap((size_t)vertex_count, -1);
	StaticCompoundShapeSettings compound;
	ShapeRefC whole;

	mesh_pieces(vertices, triangles, triangle_count, order, pieces);
	for (std::pair<int, int> const &piece : pieces)
	{
		/* (out of memory or cancelled: no more pieces, the reserve kept for the rest) */
		if (reserve.out_of_memory.load(std::memory_order_relaxed) ||
			(cancel && cancel->load(std::memory_order_relaxed)))
			return nullptr;
		VertexList points;
		IndexedTriangleList list;

		list.reserve((size_t)(piece.second - piece.first));
		for (int k = piece.first; k < piece.second; k++)
		{
			int const *t = &triangles[3 * order[(size_t)k]];
			int corner[3];
			for (int c = 0; c < 3; c++)
			{
				int v = t[c] >= 0 && t[c] < vertex_count ? t[c] : 0;
				if (remap[(size_t)v] < 0)
				{
					remap[(size_t)v] = (int)points.size();
					points.push_back(Float3(vertices[3 * v], vertices[3 * v + 1], vertices[3 * v + 2]));
				}
				corner[c] = remap[(size_t)v];
			}
			list.push_back(IndexedTriangle((uint32)corner[0], (uint32)corner[1], (uint32)corner[2], 0));
		}
		/* (the remap made ready for the next piece) */
		for (int k = piece.first; k < piece.second; k++)
		{
			int const *t = &triangles[3 * order[(size_t)k]];
			for (int c = 0; c < 3; c++)
				remap[(size_t)(t[c] >= 0 && t[c] < vertex_count ? t[c] : 0)] = -1;
		}
		MeshShapeSettings settings(std::move(points), std::move(list));
		Shape::ShapeResult shape = settings.Create();
		if (shape.HasError())
		{
			/* (a piece all of degenerate triangles has none to keep) */
			if (!cancel)
				trace("mesh: %s", shape.GetError().c_str());
			continue;
		}
		if (pieces.size() == 1)
			whole = shape.Get();
		else
			compound.AddShape(Vec3::sZero(), Quat::sIdentity(), shape.Get());
	}
	if (reserve.out_of_memory.load(std::memory_order_relaxed) ||
		(cancel && cancel->load(std::memory_order_relaxed)))
		return nullptr;
	if (pieces.size() > 1)
	{
		if (compound.mSubShapes.empty())
			return nullptr;
		if (compound.mSubShapes.size() == 1)
			return compound.mSubShapes[0].mShapePtr;
		Shape::ShapeResult shape = compound.Create();
		if (shape.HasError())
		{
			if (!cancel)
				trace("mesh: %s", shape.GetError().c_str());
			return nullptr;
		}
		whole = shape.Get();
	}
	return whole;
}

/* background BVH builder for static level BSP meshes so BSP switches never
hitch the game thread while MeshShapeSettings::Create() runs */
struct async_mesh_build
{
	std::thread worker;
	std::atomic<bool> done{false};
	std::atomic<bool> cancel{false};
	bool active = false;
	int slot = -1;
	unsigned long long key = 0;
	int vertex_count = 0;
	int triangle_count = 0;
	std::vector<float> vertices;
	std::vector<int> triangles;
	ShapeRefC result;

	~async_mesh_build()
	{
		cancel.store(true, std::memory_order_release);
		if (worker.joinable())
			worker.join();
	}
} async_mesh;

bool has_active_ragdolls(void)
{
	if (!the_world)
		return false;
	for (Ref<Ragdoll> const &ragdoll : the_world->ragdolls)
	{
		if (ragdoll && ragdoll->IsActive(false))
			return true;
	}
	return false;
}

void cancel_pending_level_mesh(void)
{
	if (!async_mesh.active)
		return;
	async_mesh.cancel.store(true, std::memory_order_release);
	if (async_mesh.worker.joinable())
		async_mesh.worker.join();
	async_mesh.active = false;
	async_mesh.result = nullptr;
	async_mesh.vertices.clear();
	async_mesh.vertices.shrink_to_fit();
	async_mesh.triangles.clear();
	async_mesh.triangles.shrink_to_fit();
	async_mesh.slot = -1;
	async_mesh.key = 0;
}

void finish_pending_level_mesh(bool wait)
{
	if (!async_mesh.active)
		return;
	if (!wait && !async_mesh.done.load(std::memory_order_acquire))
		return;
	if (async_mesh.worker.joinable())
		async_mesh.worker.join();
	async_mesh.active = false;
	ShapeRefC shape = std::move(async_mesh.result);
	unsigned long long key = async_mesh.key;
	int slot = async_mesh.slot;
	bool was_cancelled = async_mesh.cancel.load(std::memory_order_relaxed);
	async_mesh.vertices.clear();
	async_mesh.vertices.shrink_to_fit();
	async_mesh.triangles.clear();
	async_mesh.triangles.shrink_to_fit();
	async_mesh.slot = -1;
	async_mesh.key = 0;

	if (!shape || was_cancelled || !the_world || reserve.out_of_memory.load(std::memory_order_relaxed))
	{
		if (the_world && slot >= 0 && slot < (int)the_world->bodies.size() && the_world->bodies[slot].IsInvalid())
			the_world->free_bodies.push_back(slot);
		return;
	}
	level_cache_store(key, shape);
	if (slot >= 0 && slot < (int)the_world->bodies.size() && the_world->bodies[slot].IsInvalid())
	{
		BodyCreationSettings body(shape, RVec3::sZero(), Quat::sIdentity(), EMotionType::Static, layers::STATIC);
		BodyID id = the_world->system.GetBodyInterfaceNoLock().CreateAndAddBody(body, EActivation::DontActivate);
		if (!id.IsInvalid())
		{
			the_world->bodies[slot] = id;
			the_world->added[slot] = true;
			the_world->system.OptimizeBroadPhase();
		}
		else
		{
			the_world->free_bodies.push_back(slot);
		}
	}
}

int add_moving(RefConst<Shape> const &shape, float const position[3], float const rotation[4])
{
	BodyCreationSettings body(shape, RVec3(vec(position)), quat(rotation), EMotionType::Kinematic, layers::MOVING);

	/* (a mesh has no mass of its own) */
	body.mOverrideMassProperties = EOverrideMassProperties::MassAndInertiaProvided;
	body.mMassPropertiesOverride.mMass = 1.f;
	body.mMassPropertiesOverride.mInertia = Mat44::sIdentity();
	body.mCollideKinematicVsNonDynamic = false;
	BodyID id = the_world->system.GetBodyInterfaceNoLock().CreateAndAddBody(body, EActivation::DontActivate);
	if (id.IsInvalid())
	{
		trace("no body (%d of at most %d)", (int)the_world->system.GetNumBodies(), (int)the_world->system.GetMaxBodies());
		return -1;
	}
	return keep(id, true);
}

inline float pin_angle(float value)
{
	const float most = 3.05f;
	return value > most ? most : (value < -most ? -most : value);
}

}

extern "C" {

int physics_jolt_create(int maximum_bodies, float const gravity[3])
{
	physics_jolt_destroy();
	if (!room_for(WORLD_ROOM))
	{
		trace("no world: the C heap has no %u MB free in one piece", (unsigned)(WORLD_ROOM >> 20));
		return 0;
	}
	reserve.out_of_memory.store(false, std::memory_order_relaxed);
	if (!reserve.block && (reserve.block = (unsigned char *)std::malloc(RESERVE_SIZE)) == nullptr)
	{
		trace("no world: no memory for its reserve");
		return 0;
	}
	if (!registered)
	{
		Allocate = counted_allocate;
		Reallocate = counted_reallocate;
		Free = counted_free;
		AlignedAllocate = counted_aligned_allocate;
		AlignedFree = counted_aligned_free;
		Trace = trace;
		Factory::sInstance = new Factory();
		RegisterTypes();
		registered = true;
	}
	the_world = new world();
	world_generation++;
	/* (pairs and contacts: what up to eighteen awake ragdolls need, their room
	taken from the temporary allocator each step) */
	the_world->system.Init((uint)maximum_bodies, 0, 16384, 4096, the_world->layer_map, the_world->broad_filter,
		the_world->pair_filter);
	the_world->system.SetGravity(vec(gravity));
	the_world->system.SetContactListener(&the_world->contact_listener);
	{
		PhysicsSettings settings = the_world->system.GetPhysicsSettings();

		/* (a body asleep when its points move under 6 cm/s for half a second) */
		settings.mPointVelocitySleepThreshold = 0.06f;
		settings.mTimeBeforeSleep = 0.5f;
		the_world->system.SetPhysicsSettings(settings);
	}
	return 1;
}

void physics_jolt_destroy(void)
{
	cancel_pending_level_mesh();
	if (!the_world)
		return;
	for (Ref<Ragdoll> &ragdoll : the_world->ragdolls)
	{
		if (ragdoll)
			ragdoll->RemoveFromPhysicsSystem();
	}
	the_world->ragdolls.clear();
	BodyInterface &bodies = the_world->system.GetBodyInterfaceNoLock();
	for (size_t index = 0; index < the_world->bodies.size(); index++)
	{
		if (the_world->bodies[index].IsInvalid())
			continue;
		if (the_world->added[index])
			bodies.RemoveBody(the_world->bodies[index]);
		bodies.DestroyBody(the_world->bodies[index]);
	}
	delete the_world;
	the_world = nullptr;
	if (reserve.out_of_memory.load(std::memory_order_relaxed))
	{
		level_cache_clear();
		hull_cache_clear();
	}
	reserve.refusing.store(false, std::memory_order_relaxed);
	reserve_release();
}

int physics_jolt_exists(void)
{
	if (the_world)
		finish_pending_level_mesh(false);
	return the_world != nullptr;
}

unsigned int physics_jolt_generation(void)
{
	return world_generation;
}

void physics_jolt_forget_meshes(void)
{
	cancel_pending_level_mesh();
	level_cache_clear();
	hull_cache_clear();
	if (!the_world)
		reserve_release();
}

int physics_jolt_out_of_memory(void)
{
	return reserve.out_of_memory.load(std::memory_order_relaxed);
}

void physics_jolt_refuse_allocations_after(unsigned int count)
{
	reserve.refuse_after.store(count, std::memory_order_relaxed);
}

int physics_jolt_add_mesh(float const *vertices, int vertex_count, int const *triangles, int triangle_count)
{
	if (!the_world || triangle_count <= 0 || reserve.out_of_memory.load(std::memory_order_relaxed))
		return -1;
	finish_pending_level_mesh(false);
	/* (cached level BSPs for this map - checkpoint reverts and BSP back-and-forth
	switches hit here in 0 ms without rebuilding the BVH) */
	unsigned long long key = mesh_key(vertices, vertex_count, triangles, triangle_count);
	ShapeRefC shape = level_cache_find(key);
	if (!shape)
	{
		/* (build large level BSP meshes asynchronously off the game thread when no
		ragdoll is currently active, swapping the finished ShapeRefC in on a later
		tick or before the next physics step in < 0.3 ms) */
		if (triangle_count >= ASYNC_MESH_MIN_TRIANGLES && !has_active_ragdolls() &&
			reserve.refuse_after.load(std::memory_order_relaxed) == 0 &&
			!reserve.refusing.load(std::memory_order_relaxed))
		{
			if (async_mesh.active)
			{
				int old_slot = async_mesh.slot;
				cancel_pending_level_mesh();
				if (old_slot >= 0 && old_slot < (int)the_world->bodies.size() &&
					the_world->bodies[old_slot].IsInvalid())
				{
					the_world->free_bodies.push_back(old_slot);
				}
			}
			int slot = keep(BodyID(), false);
			async_mesh.vertices.assign(vertices, vertices + (size_t)vertex_count * 3);
			async_mesh.triangles.assign(triangles, triangles + (size_t)triangle_count * 3);
			async_mesh.slot = slot;
			async_mesh.key = key;
			async_mesh.vertex_count = vertex_count;
			async_mesh.triangle_count = triangle_count;
			async_mesh.result = nullptr;
			async_mesh.done.store(false, std::memory_order_release);
			async_mesh.cancel.store(false, std::memory_order_release);
			async_mesh.active = true;
			async_mesh.worker = std::thread([]()
			{
				ShapeRefC built = mesh_shape(async_mesh.vertices.data(), async_mesh.vertex_count,
					async_mesh.triangles.data(), async_mesh.triangle_count, &async_mesh.cancel);
				if (!async_mesh.cancel.load(std::memory_order_relaxed))
					async_mesh.result = std::move(built);
				async_mesh.done.store(true, std::memory_order_release);
			});
			return slot;
		}
		shape = mesh_shape(vertices, vertex_count, triangles, triangle_count);
		if (!shape)
			return -1;
		if (triangle_count >= ASYNC_MESH_MIN_TRIANGLES)
			level_cache_store(key, shape);
	}
	BodyCreationSettings body(shape, RVec3::sZero(), Quat::sIdentity(), EMotionType::Static, layers::STATIC);
	BodyID id = the_world->system.GetBodyInterfaceNoLock().CreateAndAddBody(body, EActivation::DontActivate);
	if (id.IsInvalid())
		return -1;
	return keep(id, true);
}

int physics_jolt_add_moving_mesh(float const *vertices, int vertex_count, int const *triangles, int triangle_count,
	float const position[3], float const rotation[4])
{
	if (!the_world || triangle_count <= 0 || reserve.out_of_memory.load(std::memory_order_relaxed))
		return -1;
	ShapeRefC shape = mesh_shape(vertices, vertex_count, triangles, triangle_count);
	if (!shape)
		return -1;
	return add_moving(shape, position, rotation);
}

int physics_jolt_add_moving_hull(float const *points, int point_count, float convex_radius,
	float const position[3], float const rotation[4])
{
	if (!the_world || point_count < 4 || reserve.out_of_memory.load(std::memory_order_relaxed))
		return -1;
	ShapeRefC shape = cached_hull_shape(points, point_count, convex_radius, "hull");
	if (!shape)
		return -1;
	int body = add_moving(shape, position, rotation);
	/* (a vehicle's hull slippery: a body thrown onto it slides off the back
	or the side as the vehicle drives on and turns, not carried along as
	if stuck to it; Jolt's combined friction is the square root of the
	product of the two bodies') */
	if (body >= 0)
	{
		the_world->system.GetBodyInterfaceNoLock().SetFriction(body_id(body), VEHICLE_HULL_FRICTION);
	}
	return body;
}

void physics_jolt_remove_body(int body)
{
	if (async_mesh.active && async_mesh.slot == body)
	{
		cancel_pending_level_mesh();
		if (the_world && body >= 0 && body < (int)the_world->bodies.size())
		{
			the_world->bodies[body] = BodyID();
			the_world->added[body] = false;
			the_world->free_bodies.push_back(body);
		}
		return;
	}
	finish_pending_level_mesh(false);
	BodyID id = body_id(body);
	if (id.IsInvalid())
		return;
	BodyInterface &bodies = the_world->system.GetBodyInterfaceNoLock();
	if (the_world->added[body])
		bodies.RemoveBody(id);
	bodies.DestroyBody(id);
	the_world->bodies[body] = BodyID();
	the_world->added[body] = false;
	the_world->free_bodies.push_back(body);
}

void physics_jolt_set_enabled(int body, int enabled)
{
	BodyID id = body_id(body);
	if (id.IsInvalid() || (bool)enabled == the_world->added[body])
		return;
	if (enabled)
		the_world->system.GetBodyInterfaceNoLock().AddBody(id, EActivation::DontActivate);
	else
		the_world->system.GetBodyInterfaceNoLock().RemoveBody(id);
	the_world->added[body] = enabled != 0;
}

void physics_jolt_move(int body, float const position[3], float const rotation[4], float dt)
{
	BodyID id = body_id(body);
	if (id.IsInvalid() || !the_world->added[body])
		return;
	BodyInterface &bodies = the_world->system.GetBodyInterfaceNoLock();
	RVec3 to(vec(position)), at;
	Quat turn = quat(rotation), was;

	/* (one that has not moved - a parked vehicle, a closed door: within 2 mm
	and about a tenth of a degree - is left where it is, so it sleeps: a body
	moved each step stays awake, and one awake body costs a whole step) */
	bodies.GetPositionAndRotation(id, at, was);
	if (Vec3(at - to).LengthSq() < 0.002f * 0.002f && was.IsClose(turn, 1e-6f))
	{
		if (bodies.IsActive(id))
			bodies.SetLinearAndAngularVelocity(id, Vec3::sZero(), Vec3::sZero());
		return;
	}
	bodies.MoveKinematic(id, to, turn, dt);
}

void physics_jolt_place(int body, float const position[3], float const rotation[4])
{
	BodyID id = body_id(body);
	if (id.IsInvalid() || !the_world->added[body])
		return;
	BodyInterface &bodies = the_world->system.GetBodyInterfaceNoLock();
	RVec3 to(vec(position)), at;
	Quat turn = quat(rotation), was;

	/* (still: no velocity left from a move, which the next step would carry
	on with) */
	if (bodies.IsActive(id))
		bodies.SetLinearAndAngularVelocity(id, Vec3::sZero(), Vec3::sZero());
	bodies.GetPositionAndRotation(id, at, was);
	if (Vec3(at - to).LengthSq() < 0.002f * 0.002f && was.IsClose(turn, 1e-6f))
		return;
	bodies.SetPositionAndRotation(id, to, turn, EActivation::DontActivate);
}

void physics_jolt_optimize(void)
{
	if (the_world)
		the_world->system.OptimizeBroadPhase();
}

void physics_jolt_step(float dt, int collision_steps)
{
	if (!the_world || reserve.out_of_memory.load(std::memory_order_relaxed))
		return;
	/* (guarantee any background BSP level mesh build has landed before stepping) */
	finish_pending_level_mesh(true);
	/* (adaptive CCD: keep LinearCast only on fast-moving limbs > 3-4 m/s so
	settling bodies use cheap Discrete collision detection) */
	{
		BodyInterface &bodies = the_world->system.GetBodyInterfaceNoLock();
		const float low_sq = 2.8f * 2.8f;
		const float high_sq = 4.0f * 4.0f;

		for (Ref<Ragdoll> &ragdoll : the_world->ragdolls)
		{
			if (!ragdoll || !ragdoll->IsActive(false))
				continue;
			for (BodyID id : ragdoll->GetBodyIDs())
			{
				if (!bodies.IsActive(id))
					continue;
				float speed_sq = bodies.GetLinearVelocity(id).LengthSq();
				EMotionQuality quality = bodies.GetMotionQuality(id);

				if (quality == EMotionQuality::LinearCast && speed_sq < low_sq)
					bodies.SetMotionQuality(id, EMotionQuality::Discrete);
				else if (quality == EMotionQuality::Discrete && speed_sq > high_sq)
					bodies.SetMotionQuality(id, EMotionQuality::LinearCast);
			}
		}
	}
	auto started = std::chrono::steady_clock::now();
	the_world->system.Update(dt, collision_steps > 0 ? collision_steps : 1, &the_world->temporary, &the_world->jobs);
	the_world->step_us += (unsigned long long)std::chrono::duration_cast<std::chrono::microseconds>(
		std::chrono::steady_clock::now() - started).count();
	the_world->steps++;
}

void physics_jolt_get_stats(struct physics_jolt_stats *stats)
{
	if (the_world)
		finish_pending_level_mesh(false);
	std::memset(stats, 0, sizeof(*stats));
	stats->bytes_now = memory.now.load(std::memory_order_relaxed);
	stats->bytes_peak = memory.peak.load(std::memory_order_relaxed);
	stats->allocations = memory.allocations.load(std::memory_order_relaxed);
	if (!the_world)
		return;
	stats->bodies = (int)the_world->system.GetNumBodies();
	stats->active_bodies = (int)the_world->system.GetNumActiveBodies(EBodyType::RigidBody);
	stats->step_ms_total = (float)(the_world->step_us / 1000.0);
	stats->steps = the_world->steps;
}

unsigned int physics_jolt_clock_us(void)
{
	return (unsigned int)std::chrono::duration_cast<std::chrono::microseconds>(
		std::chrono::steady_clock::now().time_since_epoch()).count();
}

/* ---------- ragdolls */

int physics_jolt_rig_create(struct physics_jolt_rig_body const *in, int count, struct physics_jolt_rig_options const *options)
{
	static const struct physics_jolt_rig_options none = { 0, 0 };

	if (!options)
		options = &none;
	if (!the_world || count <= 0 || reserve.out_of_memory.load(std::memory_order_relaxed))
		return -1;
	finish_pending_level_mesh(false);
	if (!room_for(RAGDOLL_ROOM))
	{
		trace("no ragdoll: the C heap has no %u MB free in one piece", (unsigned)(RAGDOLL_ROOM >> 20));
		return -1;
	}
	Ref<Skeleton> skeleton = new Skeleton;
	Ref<RagdollSettings> settings = new RagdollSettings;
	char name[16];

	for (int body = 0; body < count; body++)
	{
		if (in[body].parent >= body)
			return -1;
		snprintf(name, sizeof(name), "p%d", body);
		skeleton->AddJoint(name, in[body].parent);
	}
	settings->mSkeleton = skeleton;
	settings->mParts.resize(count);
	for (int body = 0; body < count; body++)
	{
		struct physics_jolt_rig_body const *b = &in[body];
		RagdollSettings::Part &part = settings->mParts[body];
		RefConst<Shape> shape;

		if (b->points && b->point_count >= 4)
		{
			shape = cached_hull_shape(b->points, b->point_count, 0.01f, "rig hull");
			if (!shape)
				return -1;
		}
		else
		{
			float small = std::min(b->half[0], std::min(b->half[1], b->half[2]));
			shape = new RotatedTranslatedShape(vec(b->box_centre), quat(b->box_rotation),
				new BoxShape(vec(b->half), small < 0.04f ? small * 0.5f : 0.02f));
		}
		part.SetShape(shape);
		part.mPosition = RVec3(vec(b->position));
		part.mRotation = quat(b->rotation);
		part.mMotionType = EMotionType::Dynamic;
		part.mObjectLayer = layers::PART;
		part.mFriction = b->friction;
		part.mRestitution = b->restitution;
		part.mLinearDamping = b->linear_damping;
		part.mAngularDamping = b->angular_damping;
		part.mMaxLinearVelocity = 60.f;
		part.mMotionQuality = (b->linear_cast && vec(b->velocity).LengthSq() >= 2.8f * 2.8f) ?
			EMotionQuality::LinearCast : EMotionQuality::Discrete;
		/* (no ghost contacts on the level mesh's inner edges, which kicked a
		part lying still on uneven ground) */
		part.mEnhancedInternalEdgeRemoval = true;
		if (options->velocity_steps > 0)
			part.mNumVelocityStepsOverride = (uint)options->velocity_steps;
		if (options->position_steps > 0)
			part.mNumPositionStepsOverride = (uint)options->position_steps;
		/* (the inertia its shape's at the mass given) */
		if (b->mass > 0.f)
		{
			part.mOverrideMassProperties = EOverrideMassProperties::CalculateInertia;
			part.mMassPropertiesOverride.mMass = b->mass;
		}
		else
			part.mOverrideMassProperties = EOverrideMassProperties::CalculateMassAndInertia;
		if (b->parent < 0 || b->joint == PHYSICS_JOLT_RIG_JOINT_NONE)
			continue;
		Quat turn_parent = quat(in[b->parent].rotation), turn = quat(b->rotation);
		Vec3 pivot = vec(b->position);
		if (b->joint == PHYSICS_JOLT_RIG_JOINT_HINGE)
		{
			Ref<HingeConstraintSettings> hinge = new HingeConstraintSettings;
			Vec3 axis1 = (turn_parent * vec(&b->parent_axes[0])).Normalized();
			Vec3 axis2 = (turn * vec(&b->axes[0])).Normalized();
			Vec3 normal1 = turn_parent * vec(&b->parent_axes[3]);
			Vec3 normal2 = turn * vec(&b->axes[3]);

			normal1 = (normal1 - axis1 * axis1.Dot(normal1)).Normalized();
			normal2 = (normal2 - axis2 * axis2.Dot(normal2)).Normalized();
			hinge->mPoint1 = hinge->mPoint2 = RVec3(pivot);
			hinge->mHingeAxis1 = axis1;
			hinge->mHingeAxis2 = axis2;
			hinge->mNormalAxis1 = normal1;
			hinge->mNormalAxis2 = normal2;
			hinge->mLimitsMin = std::min(0.f, pin_angle(b->limits[0]));
			hinge->mLimitsMax = std::max(0.f, pin_angle(b->limits[1]));
			/* (mild soft limit spring stops hard-limit bouncing on knees/elbows) */
			hinge->mLimitsSpringSettings.mMode = ESpringMode::FrequencyAndDamping;
			hinge->mLimitsSpringSettings.mFrequency = 18.f;
			hinge->mLimitsSpringSettings.mDamping = 0.9f;
			hinge->mMaxFrictionTorque = b->joint_friction;
			hinge->mNumVelocityStepsOverride = (uint)std::max(0, options->velocity_steps);
			hinge->mNumPositionStepsOverride = (uint)std::max(0, options->position_steps);
			part.mToParent = hinge;
		}
		else
		{
			Ref<SixDOFConstraintSettings> joint = new SixDOFConstraintSettings;
			Vec3 x1 = (turn_parent * vec(&b->parent_axes[0])).Normalized();
			Vec3 x2 = (turn * vec(&b->axes[0])).Normalized();
			Vec3 y1 = turn_parent * vec(&b->parent_axes[3]);
			Vec3 y2 = turn * vec(&b->axes[3]);

			y1 = (y1 - x1 * x1.Dot(y1)).Normalized();
			y2 = (y2 - x2 * x2.Dot(y2)).Normalized();
			Vec3 z1 = x1.Cross(y1).Normalized();
			Vec3 z2 = x2.Cross(y2).Normalized();
			y1 = z1.Cross(x1).Normalized();
			y2 = z2.Cross(x2).Normalized();

			/* (true elliptical cone swing limits: center the parent constraint
			frame at the midpoint of the asymmetric Y/Z swing ranges so Jolt's
			symmetric ESwingType::Cone preserves anatomical asymmetry without
			allowing sqrt(2)x diagonal over-bending, while guaranteeing the
			initial dying pose stays inside the ellipse) */
			float min_x = pin_angle(b->limits[0]), max_x = pin_angle(b->limits[1]);
			float min_y = pin_angle(b->limits[2]), max_y = pin_angle(b->limits[3]);
			float min_z = pin_angle(b->limits[4]), max_z = pin_angle(b->limits[5]);
			if (min_x > max_x) std::swap(min_x, max_x);
			if (min_y > max_y) std::swap(min_y, max_y);
			if (min_z > max_z) std::swap(min_z, max_z);
			float mid_y = 0.5f * (min_y + max_y);
			float mid_z = 0.5f * (min_z + max_z);
			float half_y = std::max(0.035f, 0.5f * (max_y - min_y));
			float half_z = std::max(0.035f, 0.5f * (max_z - min_z));
			Quat q_mid = (Quat::sRotation(z1, mid_z) * Quat::sRotation(y1, mid_y)).Normalized();
			Vec3 cx1 = (q_mid * x1).Normalized();
			Vec3 cy1 = (q_mid * y1).Normalized();
			Vec3 cz1 = cx1.Cross(cy1).Normalized();
			cy1 = cz1.Cross(cx1).Normalized();
			{
				Mat44 f1(Vec4(cx1, 0.f), Vec4(cy1, 0.f), Vec4(cz1, 0.f), Vec4(0.f, 0.f, 0.f, 1.f));
				Mat44 f2(Vec4(x2, 0.f), Vec4(y2, 0.f), Vec4(z2, 0.f), Vec4(0.f, 0.f, 0.f, 1.f));
				Quat q_rel = (f1.GetQuaternion().Conjugated() * f2.GetQuaternion()).Normalized();
				Quat swing, twist;

				q_rel.GetSwingTwist(swing, twist);
				if (swing.GetW() < 0.f)
					swing = -swing;
				if (twist.GetW() < 0.f)
					twist = -twist;
				float sy = std::sin(half_y * 0.5f);
				float sz = std::sin(half_z * 0.5f);
				float u = sy > 1e-4f ? swing.GetY() / sy : 0.f;
				float v = sz > 1e-4f ? swing.GetZ() / sz : 0.f;
				float r2 = u * u + v * v;
				if (r2 > 0.90f)
				{
					float scale = std::sqrt(r2 / 0.90f);
					half_y = std::min(3.05f, 2.f * std::asin(std::min(0.999f, sy * scale)));
					half_z = std::min(3.05f, 2.f * std::asin(std::min(0.999f, sz * scale)));
				}
				float t0 = 2.f * std::atan2(twist.GetX(), twist.GetW());
				if (t0 < min_x)
					min_x = std::max(-3.05f, t0 - 0.035f);
				if (t0 > max_x)
					max_x = std::min(3.05f, t0 + 0.035f);
			}

			joint->mNumVelocityStepsOverride = (uint)std::max(0, options->velocity_steps);
			joint->mNumPositionStepsOverride = (uint)std::max(0, options->position_steps);
			joint->mPosition1 = joint->mPosition2 = RVec3(pivot);
			joint->mAxisX1 = cx1;
			joint->mAxisY1 = cy1;
			joint->mAxisX2 = x2;
			joint->mAxisY2 = y2;
			joint->mSwingType = ESwingType::Cone;
			joint->MakeFixedAxis(SixDOFConstraintSettings::TranslationX);
			joint->MakeFixedAxis(SixDOFConstraintSettings::TranslationY);
			joint->MakeFixedAxis(SixDOFConstraintSettings::TranslationZ);
			joint->SetLimitedAxis(SixDOFConstraintSettings::RotationX, min_x, max_x);
			joint->SetLimitedAxis(SixDOFConstraintSettings::RotationY, -half_y, half_y);
			joint->SetLimitedAxis(SixDOFConstraintSettings::RotationZ, -half_z, half_z);
			for (int axis = 0; axis < 3; axis++)
			{
				SixDOFConstraintSettings::EAxis which = (SixDOFConstraintSettings::EAxis)(SixDOFConstraintSettings::RotationX + axis);
				joint->mMaxFriction[which] = b->joint_friction;
			}
			part.mToParent = joint;
		}
	}
	/* (the masses and inertia made steady for the joints - a part no more
	than 1:8 its parent, a parent's inertia at least its children's: Jolt's,
	from Havok's "Stop my constraints from blowing up") */
	settings->Stabilize();
	settings->CalculateConstraintPriorities();
	{
		Array<Mat44> joints(count);
		for (int body = 0; body < count; body++)
			joints[body] = Mat44::sRotationTranslation(quat(in[body].rotation), vec(in[body].position));
		/* (parts joined, or overlapping as it died, never meet) */
		settings->DisableParentChildCollisions(joints.data(), 0.f);
		/* (nor parts two joints or fewer apart - a bone and the one above it,
		two on one joint -: only the limbs meet the trunk and each other, and
		the parts that pinched each other at a joint no longer fight it) */
		GroupFilterTable *table = const_cast<GroupFilterTable *>(
			static_cast<GroupFilterTable const *>(settings->mParts[0].mCollisionGroup.GetGroupFilter()));
		if (table)
		{
			for (int a = 0; a < count; a++)
				for (int b = a + 1; b < count; b++)
				{
					int pa = in[a].parent, pb = in[b].parent;
					if (pa == b || pb == a || (pa >= 0 && pa == pb) || (pb >= 0 && in[pb].parent == a) ||
						(pa >= 0 && in[pa].parent == b))
						table->DisableCollision(a, b);
				}
		}
	}
	settings->CalculateBodyIndexToConstraintIndex();
	settings->CalculateConstraintIndexToBodyIdxPair();
	Ref<Ragdoll> ragdoll = settings->CreateRagdoll(++the_world->ragdoll_groups, 0, &the_world->system);
	if (!ragdoll)
		return -1;
	ragdoll->AddToPhysicsSystem(EActivation::Activate);
	BodyInterface &bodies = the_world->system.GetBodyInterfaceNoLock();
	for (int body = 0; body < count; body++)
		bodies.SetLinearAndAngularVelocity(ragdoll->GetBodyID(body), vec(in[body].velocity), vec(in[body].angular_velocity));
	for (size_t slot = 0; slot < the_world->ragdolls.size(); slot++)
	{
		if (!the_world->ragdolls[slot])
		{
			the_world->ragdolls[slot] = ragdoll;
			return (int)slot;
		}
	}
	the_world->ragdolls.push_back(ragdoll);
	return (int)the_world->ragdolls.size() - 1;
}

void physics_jolt_rig_destroy(int ragdoll)
{
	Ragdoll *r = ragdoll_get(ragdoll);
	if (!r)
		return;
	r->RemoveFromPhysicsSystem();
	the_world->ragdolls[ragdoll] = nullptr;
}

void physics_jolt_rig_get_body(int ragdoll, int body, float position[3], float rotation[4])
{
	Ragdoll *r = ragdoll_get(ragdoll);
	if (!r || body < 0 || body >= (int)r->GetBodyCount())
		return;
	RVec3 p;
	Quat q;
	the_world->system.GetBodyInterfaceNoLock().GetPositionAndRotation(r->GetBodyID(body), p, q);
	position[0] = (float)p.GetX();
	position[1] = (float)p.GetY();
	position[2] = (float)p.GetZ();
	rotation[0] = q.GetX();
	rotation[1] = q.GetY();
	rotation[2] = q.GetZ();
	rotation[3] = q.GetW();
}

void physics_jolt_rig_get_poses(int ragdoll, float *positions, float *rotations, int count)
{
	Ragdoll *r = ragdoll_get(ragdoll);
	if (!r || !positions || !rotations || count <= 0)
		return;
	int body_count = (int)r->GetBodyCount();
	if (count > body_count)
		count = body_count;
	BodyInterface &bodies = the_world->system.GetBodyInterfaceNoLock();
	for (int body = 0; body < count; body++)
	{
		RVec3 p;
		Quat q;
		bodies.GetPositionAndRotation(r->GetBodyID(body), p, q);
		positions[3 * body + 0] = (float)p.GetX();
		positions[3 * body + 1] = (float)p.GetY();
		positions[3 * body + 2] = (float)p.GetZ();
		rotations[4 * body + 0] = q.GetX();
		rotations[4 * body + 1] = q.GetY();
		rotations[4 * body + 2] = q.GetZ();
		rotations[4 * body + 3] = q.GetW();
	}
}

void physics_jolt_rig_add_velocity(int ragdoll, int body, float const velocity[3])
{
	Ragdoll *r = ragdoll_get(ragdoll);
	if (!r || body < 0 || body >= (int)r->GetBodyCount())
		return;
	BodyInterface &bodies = the_world->system.GetBodyInterfaceNoLock();
	BodyID id = r->GetBodyID(body);
	Vec3 next = bodies.GetLinearVelocity(id) + vec(velocity);
	bodies.SetLinearVelocity(id, next);
	if (next.LengthSq() > 3.5f * 3.5f)
		bodies.SetMotionQuality(id, EMotionQuality::LinearCast);
	/* (activate every body of the woken rig and reset its sleep timer so Jolt
	cannot re-sleep it on the very next substep) */
	for (BodyID part_id : r->GetBodyIDs())
		bodies.ActivateBody(part_id);
}

void physics_jolt_rig_add_velocities(int ragdoll, float const *velocities, int count, int uniform)
{
	Ragdoll *r = ragdoll_get(ragdoll);
	if (!r || !velocities || count <= 0)
		return;
	int body_count = (int)r->GetBodyCount();
	if (count > body_count)
		count = body_count;
	BodyInterface &bodies = the_world->system.GetBodyInterfaceNoLock();
	bool any = false;
	/* Physical velocity ceiling (~16 m/s) prevents stacked rapid multi-detonations
	(e.g. Needler supercombine + stuck needles or chain grenades) from accelerating
	ragdoll bodies to unphysical orbit velocities while preserving strong blast throws. */
	const float kMaxAddSpeed = 16.0f;
	if (uniform)
	{
		Vec3 add = vec(velocities);
		if (add.GetX() == 0.f && add.GetY() == 0.f && add.GetZ() == 0.f)
			return;
		any = true;
		for (int body = 0; body < count; body++)
		{
			BodyID id = r->GetBodyID(body);
			Vec3 cur = bodies.GetLinearVelocity(id);
			Vec3 next = cur + add;
			float limit = std::max(cur.Length(), kMaxAddSpeed);
			float nlen = next.Length();
			if (nlen > limit && nlen > 1e-5f)
				next *= (limit / nlen);
			bodies.SetLinearVelocity(id, next);
			if (next.LengthSq() > 3.5f * 3.5f)
				bodies.SetMotionQuality(id, EMotionQuality::LinearCast);
		}
	}
	else
	{
		for (int body = 0; body < count; body++)
		{
			float const *v = &velocities[3 * body];
			if (v[0] == 0.f && v[1] == 0.f && v[2] == 0.f)
				continue;
			any = true;
			BodyID id = r->GetBodyID(body);
			Vec3 cur = bodies.GetLinearVelocity(id);
			Vec3 next = cur + vec(v);
			float limit = std::max(cur.Length(), kMaxAddSpeed);
			float nlen = next.Length();
			if (nlen > limit && nlen > 1e-5f)
				next *= (limit / nlen);
			bodies.SetLinearVelocity(id, next);
			if (next.LengthSq() > 3.5f * 3.5f)
				bodies.SetMotionQuality(id, EMotionQuality::LinearCast);
		}
	}
	/* (explicitly activate every body of the woken rig and reset every body's
	sleep timer so Jolt does not re-sleep the rig on the next substep) */
	if (any)
	{
		for (BodyID part_id : r->GetBodyIDs())
			bodies.ActivateBody(part_id);
	}
}

static void drive_body(BodyInterface &bodies, BodyID id, int body, float const position[3], float const rotation[4],
	float dt, float weight)
{
	weight = std::min(weight, 1.f);
	if (!position && !rotation)
	{
		if (body > 0)
		{
			Vec3 w = bodies.GetAngularVelocity(id);
			bodies.SetAngularVelocity(id, w * (1.f - weight));
			bodies.ActivateBody(id);
		}
		return;
	}
	if (!position || !rotation)
		return;
	RVec3 now;
	Quat turned;
	bodies.GetPositionAndRotation(id, now, turned);
	Vec3 there = vec(position);
	Quat goal = quat(rotation);
	if (!there.IsNaN() && !goal.IsNaN())
	{
		/* (damped angular motor drive: child limbs are held by their joint
		constraints and driven purely in rotation so gravity and wall contacts
		act freely without hover; root pelvis leaves Z free under gravity and
		only gently guides horizontal momentum) */
		Quat diff = (goal * turned.Conjugated()).Normalized();
		if (diff.GetW() < 0.f)
			diff = -diff;
		Vec3 axis;
		float angle;
		diff.GetAxisAngle(axis, angle);
		float angular_speed = std::min(angle / dt, 12.f);
		Vec3 angular = axis * angular_speed;
		Vec3 w = bodies.GetAngularVelocity(id);
		Vec3 next_w = w + (angular - w) * weight;

		if (body == 0)
		{
			Vec3 linear = (there - Vec3(now)) / dt;
			Vec3 v = bodies.GetLinearVelocity(id);
			float horiz_len = std::sqrt(linear.GetX() * linear.GetX() + linear.GetY() * linear.GetY());
			if (horiz_len > 6.f)
			{
				float s = 6.f / horiz_len;
				linear.SetX(linear.GetX() * s);
				linear.SetY(linear.GetY() * s);
			}
			float root_lin_weight = weight * 0.35f;
			Vec3 next_v(
				v.GetX() + (linear.GetX() - v.GetX()) * root_lin_weight,
				v.GetY() + (linear.GetY() - v.GetY()) * root_lin_weight,
				v.GetZ());
			bodies.SetLinearAndAngularVelocity(id, next_v, next_w);
		}
		else
		{
			bodies.SetAngularVelocity(id, next_w);
		}
		bodies.ActivateBody(id);
	}
}

void physics_jolt_rig_drive(int ragdoll, int body, float const position[3], float const rotation[4], float dt,
	float weight)
{
	Ragdoll *r = ragdoll_get(ragdoll);
	if (!r || body < 0 || body >= (int)r->GetBodyCount() || !(dt > 0.f) || !(weight > 0.f))
		return;
	drive_body(the_world->system.GetBodyInterfaceNoLock(), r->GetBodyID(body), body, position, rotation, dt, weight);
}

void physics_jolt_rig_drive_batch(int ragdoll, float const *positions, float const *rotations,
	float const *weights, int count, float dt)
{
	Ragdoll *r = ragdoll_get(ragdoll);
	if (!r || !weights || count <= 0 || !(dt > 0.f))
		return;
	int body_count = (int)r->GetBodyCount();
	if (count > body_count)
		count = body_count;
	BodyInterface &bodies = the_world->system.GetBodyInterfaceNoLock();
	for (int body = 0; body < count; body++)
	{
		float weight = weights[body];
		if (!(weight > 0.f))
			continue;
		drive_body(bodies, r->GetBodyID(body), body,
			positions ? &positions[3 * body] : nullptr,
			rotations ? &rotations[4 * body] : nullptr,
			dt, weight);
	}
}

int physics_jolt_rig_active(int ragdoll)
{
	Ragdoll *r = ragdoll_get(ragdoll);
	return r && r->IsActive();
}

void physics_jolt_rig_set_active(int ragdoll, int active)
{
	Ragdoll *r = ragdoll_get(ragdoll);
	if (!r)
		return;
	BodyInterface &bodies = the_world->system.GetBodyInterfaceNoLock();
	if (active)
	{
		for (BodyID id : r->GetBodyIDs())
			bodies.ActivateBody(id);
	}
	else
	{
		for (BodyID id : r->GetBodyIDs())
			bodies.DeactivateBody(id);
	}
}

}
