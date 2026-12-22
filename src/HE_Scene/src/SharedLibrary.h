#pragma once
// Run-time loading of an optional vendor library (libphonon, steam_api) from the
// directory of the engine library. Private to HorizonScene; the functions are
// inline so moduleDirectory() answers for the module that includes this.
#include <string>

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#else
#  include <dlfcn.h>
#endif

namespace HE::sharedlib {

using LibHandle = void*;

inline LibHandle openLibrary(const std::string& path)
{
#if defined(_WIN32)
    return reinterpret_cast<LibHandle>(LoadLibraryA(path.c_str()));
#else
    return dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
#endif
}

inline void closeLibrary(LibHandle h)
{
    if (!h) return;
#if defined(_WIN32)
    FreeLibrary(reinterpret_cast<HMODULE>(h));
#else
    dlclose(h);
#endif
}

inline void* findSymbol(LibHandle h, const char* name)
{
#if defined(_WIN32)
    return reinterpret_cast<void*>(GetProcAddress(reinterpret_cast<HMODULE>(h), name));
#else
    return dlsym(h, name);
#endif
}

// The directory the engine library (the one holding this code) lives in; the
// game ships the vendor libraries right beside it.
inline std::string moduleDirectory()
{
    std::string path;
#if defined(_WIN32)
    HMODULE mod = nullptr;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                           GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCSTR>(&moduleDirectory), &mod))
    {
        char buf[MAX_PATH * 4] = {};
        const DWORD n = GetModuleFileNameA(mod, buf, static_cast<DWORD>(sizeof(buf)));
        if (n > 0 && n < sizeof(buf)) path.assign(buf, n);
    }
    const size_t slash = path.find_last_of("\\/");
#else
    Dl_info info{};
    if (dladdr(reinterpret_cast<void*>(&moduleDirectory), &info) && info.dli_fname)
        path = info.dli_fname;
    const size_t slash = path.find_last_of('/');
#endif
    return slash == std::string::npos ? std::string() : path.substr(0, slash);
}

} // namespace HE::sharedlib
