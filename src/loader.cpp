// The host side of yurba-html-webrtc.dll: finds and loads it next to the module this code is linked into, gives it this
// module's allocator and asks for the engine. The DLL stays loaded for the life of the process.
#include <yurba/html/rtc/rtc.h>

#include <windows.h>

#include <mutex>
#include <new>
#include <string>

namespace
{
	constexpr int k_abi = 2; // yurba_html_webrtc_engine checks it: 2 added rtc_peer::write_frame

	void* host_alloc(size_t n, size_t align)
	{
		if(align > __STDCPP_DEFAULT_NEW_ALIGNMENT__) return ::operator new(n, std::align_val_t(align), std::nothrow);
		return ::operator new(n, std::nothrow);
	}

	void host_free(void* p, size_t align)
	{
		if(align > __STDCPP_DEFAULT_NEW_ALIGNMENT__)
			::operator delete(p, std::align_val_t(align));
		else
			::operator delete(p);
	}

	std::wstring own_folder()
	{
		HMODULE self = nullptr;
		GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
		                   reinterpret_cast<LPCWSTR>(&own_folder), &self);

		wchar_t path[MAX_PATH * 2];
		DWORD n = GetModuleFileNameW(self, path, DWORD(std::size(path)));
		std::wstring p(path, n);

		size_t slash = p.find_last_of(L"\\/");
		return slash == std::wstring::npos ? std::wstring() : p.substr(0, slash + 1);
	}

	std::once_flag g_once;
	std::shared_ptr<yurba::html::rtc_engine> g_engine;
} // namespace

namespace yurba::html::rtc
{
	std::shared_ptr<html::rtc_engine> engine(std::shared_ptr<html::video_codecs> codecs)
	{
		std::call_once(g_once,
		               [&]
		               {
						   HMODULE dll =
							   LoadLibraryExW((own_folder() + L"yurba-html-webrtc.dll").c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
						   if(!dll) return;

						   using set_alloc_fn = void (*)(void* (*) (size_t, size_t), void (*)(void*, size_t));
						   using engine_fn = html::rtc_engine* (*) (int, std::shared_ptr<html::video_codecs>*);

						   auto set_alloc = reinterpret_cast<set_alloc_fn>(GetProcAddress(dll, "yurba_html_webrtc_set_allocator"));
						   auto make = reinterpret_cast<engine_fn>(GetProcAddress(dll, "yurba_html_webrtc_engine"));
						   if(!set_alloc || !make) return;

						   set_alloc(host_alloc, host_free);
						   html::rtc_engine* e = make(k_abi, &codecs);
						   // never freed: the DLL's threads outlive every page
						   if(e) g_engine = std::shared_ptr<html::rtc_engine>(e, [](html::rtc_engine*) {});
					   });
		return g_engine;
	}
} // namespace yurba::html::rtc
