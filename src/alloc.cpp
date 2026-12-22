// The DLL allocates its C++ objects from the host's heap: strings, vectors and shared objects cross the engine
// interface in both directions, and the host may replace operator new (YurbaBrowser uses mimalloc). The loader hands
// its allocator over right after LoadLibrary (yurba_html_webrtc_set_allocator); what static initializers allocate before that
// comes from a private heap and is recognized when freed. C code inside libwebrtc (malloc) keeps the CRT
// heap: none of it crosses.
#include <windows.h>

#include <atomic>
#include <cstddef>
#include <cstdlib>
#include <new>

namespace
{
	using alloc_fn = void* (*) (size_t size, size_t align);
	using free_fn = void (*)(void* p, size_t align);

	std::atomic<alloc_fn> g_alloc{nullptr};
	std::atomic<free_fn> g_free{nullptr};

	constexpr int k_early_max = 4096;
	void* g_early[k_early_max];
	std::atomic<int> g_early_count{0};
	SRWLOCK g_early_lock = SRWLOCK_INIT;

	HANDLE early_heap()
	{
		static HANDLE heap = HeapCreate(0, 0, 0);
		return heap;
	}

	void* early_alloc(size_t n, size_t align)
	{
		if(align > 16) return nullptr; // static initializers never ask for more

		void* p = HeapAlloc(early_heap(), 0, n ? n : 1);
		if(!p) return nullptr;

		AcquireSRWLockExclusive(&g_early_lock);
		int i = g_early_count.load();
		if(i < k_early_max)
		{
			g_early[i] = p;
			g_early_count.store(i + 1);
		}
		ReleaseSRWLockExclusive(&g_early_lock);

		return p;
	}

	bool early_free(void* p)
	{
		if(!g_early_count.load(std::memory_order_relaxed)) return false;

		AcquireSRWLockExclusive(&g_early_lock);
		int n = g_early_count.load();
		for(int i = 0; i < n; i++)
		{
			if(g_early[i] != p) continue;
			g_early[i] = g_early[n - 1];
			g_early_count.store(n - 1);
			ReleaseSRWLockExclusive(&g_early_lock);
			HeapFree(early_heap(), 0, p);
			return true;
		}

		ReleaseSRWLockExclusive(&g_early_lock);
		return false;
	}

	void* allocate(size_t n, size_t align)
	{
		alloc_fn a = g_alloc.load(std::memory_order_acquire);
		void* p = a ? a(n, align) : early_alloc(n, align);

		// built without exceptions, as all of libwebrtc: out of memory ends the process, as it does in Chrome
		if(!p) std::abort();
		return p;
	}

	void* allocate_nothrow(size_t n, size_t align) noexcept
	{
		alloc_fn a = g_alloc.load(std::memory_order_acquire);
		return a ? a(n, align) : early_alloc(n, align);
	}

	void release(void* p, size_t align) noexcept
	{
		if(!p || early_free(p)) return;

		free_fn f = g_free.load(std::memory_order_acquire);
		if(f) f(p, align);
	}
} // namespace

extern "C" __declspec(dllexport) void yurba_html_webrtc_set_allocator(alloc_fn a, free_fn f)
{
	g_free.store(f, std::memory_order_release);
	g_alloc.store(a, std::memory_order_release);
}

void* operator new(size_t n)
{
	return allocate(n, 0);
}

void* operator new[](size_t n)
{
	return allocate(n, 0);
}

void* operator new(size_t n, const std::nothrow_t&) noexcept
{
	return allocate_nothrow(n, 0);
}

void* operator new[](size_t n, const std::nothrow_t&) noexcept
{
	return allocate_nothrow(n, 0);
}

void* operator new(size_t n, std::align_val_t al)
{
	return allocate(n, size_t(al));
}

void* operator new[](size_t n, std::align_val_t al)
{
	return allocate(n, size_t(al));
}

void* operator new(size_t n, std::align_val_t al, const std::nothrow_t&) noexcept
{
	return allocate_nothrow(n, size_t(al));
}

void* operator new[](size_t n, std::align_val_t al, const std::nothrow_t&) noexcept
{
	return allocate_nothrow(n, size_t(al));
}

void operator delete(void* p) noexcept
{
	release(p, 0);
}

void operator delete[](void* p) noexcept
{
	release(p, 0);
}

void operator delete(void* p, size_t) noexcept
{
	release(p, 0);
}

void operator delete[](void* p, size_t) noexcept
{
	release(p, 0);
}

void operator delete(void* p, const std::nothrow_t&) noexcept
{
	release(p, 0);
}

void operator delete[](void* p, const std::nothrow_t&) noexcept
{
	release(p, 0);
}

void operator delete(void* p, std::align_val_t al) noexcept
{
	release(p, size_t(al));
}

void operator delete[](void* p, std::align_val_t al) noexcept
{
	release(p, size_t(al));
}

void operator delete(void* p, size_t, std::align_val_t al) noexcept
{
	release(p, size_t(al));
}

void operator delete[](void* p, size_t, std::align_val_t al) noexcept
{
	release(p, size_t(al));
}

void operator delete(void* p, std::align_val_t al, const std::nothrow_t&) noexcept
{
	release(p, size_t(al));
}

void operator delete[](void* p, std::align_val_t al, const std::nothrow_t&) noexcept
{
	release(p, size_t(al));
}
