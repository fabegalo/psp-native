#pragma once
#include "psprecomp/common.hpp"
#include "psprecomp/sha256.hpp"
#include <filesystem>
#include <vector>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace pspnative::host {
struct OwnedHandle {
    HANDLE h;
    ~OwnedHandle(){if(h&&h!=INVALID_HANDLE_VALUE)CloseHandle(h);}
};
struct Exchange {
    std::uint8_t* data;
    std::size_t size;
    ~Exchange(){if(data){SecureZeroMemory(data,size);UnmapViewOfFile(data);}}
};
// Pass only an anonymous, bounded mapping to a pinned local executable.
template<class Prepare,class Consume>
auto verified_exchange(const wchar_t* path,const char* pin,DWORD size,
                       const std::wstring& parameters,Prepare prepare,Consume consume){
    if(!path||!pin||!std::filesystem::path(path).is_absolute())
        throw psprecomp::Error("Expected an absolute helper path and SHA-256");
    OwnedHandle executable{CreateFileW(path,GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,0,nullptr)};
    if(executable.h==INVALID_HANDLE_VALUE||_stricmp(psprecomp::sha256_file(path).c_str(),pin)!=0)
        throw psprecomp::Error("Helper verification failed");
    SECURITY_ATTRIBUTES security{sizeof(SECURITY_ATTRIBUTES),nullptr,TRUE};
    OwnedHandle mapping{CreateFileMappingW(INVALID_HANDLE_VALUE,&security,PAGE_READWRITE,0,size,nullptr)};
    if(!mapping.h)throw psprecomp::Error("Helper mapping creation failed");
    Exchange area{static_cast<std::uint8_t*>(MapViewOfFile(mapping.h,FILE_MAP_ALL_ACCESS,0,0,size)),size};
    if(!area.data)throw psprecomp::Error("Helper mapping failed");
    prepare(area.data);
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb=sizeof(startup);
    SIZE_T needed=0;
    InitializeProcThreadAttributeList(nullptr,1,0,&needed);
    std::vector<std::uint8_t> attributes(needed);
    startup.lpAttributeList=reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributes.data());
    if(!InitializeProcThreadAttributeList(startup.lpAttributeList,1,0,&needed))
        throw psprecomp::Error("Helper process attributes unavailable");
    PROCESS_INFORMATION process{};
    auto args=L"psp-helper "+std::to_wstring(reinterpret_cast<std::uintptr_t>(mapping.h))+L" "+parameters;
    const bool started=UpdateProcThreadAttribute(startup.lpAttributeList,0,PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
        &mapping.h,sizeof(mapping.h),nullptr,nullptr)&&CreateProcessW(path,args.data(),nullptr,nullptr,TRUE,
        CREATE_NO_WINDOW|EXTENDED_STARTUPINFO_PRESENT,nullptr,nullptr,&startup.StartupInfo,&process);
    DeleteProcThreadAttributeList(startup.lpAttributeList);
    if(!started)throw psprecomp::Error("Helper could not start");
    OwnedHandle child{process.hProcess},thread{process.hThread};
    if(WaitForSingleObject(child.h,5000)!=WAIT_OBJECT_0){
        TerminateProcess(child.h,1);WaitForSingleObject(child.h,1000);
        throw psprecomp::Error("Helper timed out");
    }
    DWORD code=0;
    if(!GetExitCodeProcess(child.h,&code)||code)throw psprecomp::Error("Helper failed, status "+std::to_string(code));
    return consume(area.data);
}
}
