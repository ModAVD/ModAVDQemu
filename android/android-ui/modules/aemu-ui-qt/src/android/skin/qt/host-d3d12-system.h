// SPDX-License-Identifier: Apache-2.0
#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d12.h>

// Keep the optional renderer path optional at process load time. Resolve the
// OS runtime from System32, not an untrusted working-directory DLL. The module
// is retained for the process lifetime so outstanding COM resources stay valid.
inline HRESULT createHostD3D12Device(IUnknown* adapter,D3D_FEATURE_LEVEL level,
                                    REFIID iid,void** output) {
    static HMODULE runtime=LoadLibraryExW(L"d3d12.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
    static const auto create=runtime ? reinterpret_cast<decltype(&D3D12CreateDevice)>(
        GetProcAddress(runtime,"D3D12CreateDevice")) : nullptr;
    return create ? create(adapter,level,iid,output) : HRESULT_FROM_WIN32(ERROR_MOD_NOT_FOUND);
}
