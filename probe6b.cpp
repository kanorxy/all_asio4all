#include <windows.h>
#include <stdio.h>
struct ACI { DWORD cbSize; LPCWSTR d; LPCWSTR r; LPCWSTR a; HMODULE m; DWORD f; BYTE* b; ULONG bl; ULONG bo; void* x; DWORD dw; };
int WINAPI wWinMain(HINSTANCE,HINSTANCE,LPWSTR,int){
  HMODULE kb=GetModuleHandleW(L"kernelbase.dll");
  typedef HANDLE(*PC)(ACI*); typedef BOOL(*PA)(HANDLE,ULONG_PTR*);
  auto c=(PC)GetProcAddress(kb,"CreateActCtxW");
  auto a=(PA)GetProcAddress(kb,"ActivateActCtx");
  printf("sizeof=%zu\n",sizeof(ACI));
  const wchar_t* M=L"<assembly xmlns='urn:schemas-microsoft-com:asm.v1' manifestVersion='1.0'><dependency><dependentAssembly><assemblyIdentity type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'/></dependentAssembly></dependency></assembly>";
  static BYTE buf[512]; memcpy(buf,M,(wcslen(M)+1)*2);
  ACI ci={}; ci.cbSize=sizeof(ACI); ci.b=buf; ci.bl=(ULONG)(wcslen(M)+1)*2; ci.bo=ci.bl;
  HANDLE h=c(&ci);
  printf("CreateActCtxW -> %p err=%lu\n",(void*)h,GetLastError());
  if(!h) return 3;
  ULONG_PTR cookie=0; BOOL ok=a(h,&cookie);
  printf("Activate -> %d err=%lu\n",ok,GetLastError());
  HMODULE cc=LoadLibraryW(L"comctl32.dll");
  wchar_t p[MAX_PATH]; GetModuleFileNameW(cc,p,MAX_PATH);
  printf("comctl32 -> %ls\n",p);
  return 0;
}
