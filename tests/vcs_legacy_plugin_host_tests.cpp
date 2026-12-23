#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <modloader/modloader.h>
#include <modloader/vcs_bridge/legacy_plugin_protocol.hpp>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
using namespace modloader::vcs_legacy_plugin;

namespace {
bool WriteAll(HANDLE p,const void* d,DWORD n){auto b=(const unsigned char*)d;DWORD t=0;while(t<n){DWORD w=0;if(!WriteFile(p,b+t,n-t,&w,nullptr)||!w)return false;t+=w;}return true;}
bool ReadAll(HANDLE p,void* d,DWORD n){auto b=(unsigned char*)d;DWORD t=0;while(t<n){DWORD r=0;if(!ReadFile(p,b+t,n-t,&r,nullptr)||!r)return false;t+=r;}return true;}
bool Check(bool v,const char* m){if(!v)std::fprintf(stderr,"legacy plugin worker test failed: %s\n",m);return v;}
bool Exchange(HANDLE p,uint64_t id,const RequestPayload& q,const void* tail,uint32_t tail_size,std::vector<unsigned char>& out){
 std::vector<unsigned char> data(sizeof(q)+tail_size);std::memcpy(data.data(),&q,sizeof(q));if(tail_size)std::memcpy(data.data()+sizeof(q),tail,tail_size);
 MessageHeader h{};h.magic=kMagic;h.major=kMajorVersion;h.minor=kMinorVersion;h.kind=MessageRequest;h.header_size=sizeof(h);h.payload_size=(uint32_t)data.size();h.request_id=id;
 if(!WriteAll(p,&h,sizeof(h))||!WriteAll(p,data.data(),(DWORD)data.size()))return false;
 MessageHeader r{};if(!ReadAll(p,&r,sizeof(r))||!ValidateHeader(r)||r.kind!=MessageResponse||r.request_id!=id)return false;
 out.resize(r.payload_size);return !r.payload_size||ReadAll(p,out.data(),r.payload_size);
}
bool Simple(HANDLE p,uint64_t& id,uint32_t op){RequestPayload q{};q.operation=op;std::vector<unsigned char> out;if(!Exchange(p,id++,q,nullptr,0,out)||out.size()!=sizeof(CallbackResult))return false;CallbackResult r{};std::memcpy(&r,out.data(),sizeof(r));return r.status==StatusSuccess&&r.callback_result==0;}
bool FileCall(HANDLE p,uint64_t& id,uint32_t op,const FileRecord& f,const std::string& path,CallbackResult& result){
 RequestPayload q{};q.operation=op;q.file_record_size=sizeof(f);q.trailing_data_size=(uint32_t)path.size();
 std::vector<unsigned char> tail(sizeof(f)+path.size());std::memcpy(tail.data(),&f,sizeof(f));std::memcpy(tail.data()+sizeof(f),path.data(),path.size());
 std::vector<unsigned char> out;if(!Exchange(p,id++,q,tail.data(),(uint32_t)tail.size(),out)||out.size()!=sizeof(result))return false;
 std::memcpy(&result,out.data(),sizeof(result));return result.status==StatusSuccess;
}
std::string Q(const char* s){return std::string("\"")+s+"\"";}
}
int main(int argc,char** argv){
 if(!Check(argc==3,"expected x86 worker and fixture paths"))return 1;
 char cwd[MAX_PATH]{};if(!Check(GetCurrentDirectoryA(MAX_PATH,cwd)!=0,"could not get working directory"))return 1;
 char pipe_name[128]{};sprintf_s(pipe_name, sizeof(pipe_name), "\\\\.\\pipe\\MolidumLegacyPlugin_%lu", (unsigned long)GetCurrentProcessId());
 HANDLE pipe=CreateNamedPipeA(pipe_name,PIPE_ACCESS_DUPLEX,PIPE_TYPE_BYTE|PIPE_READMODE_BYTE|PIPE_NOWAIT,1,4096,4096,5000,nullptr);
 if(!Check(pipe!=INVALID_HANDLE_VALUE,"could not create named pipe"))return 1;
 std::string cmd=Q(argv[1])+" --pipe "+Q(pipe_name)+" --module "+Q(argv[2])+" --game-root "+Q(cwd)+" --plugin-dir "+Q(cwd);
 std::vector<char> cmdline(cmd.begin(),cmd.end());cmdline.push_back(0);
 STARTUPINFOA si{};si.cb=sizeof(si);PROCESS_INFORMATION pi{};
 if(!CreateProcessA(nullptr,cmdline.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,nullptr,&si,&pi)){CloseHandle(pipe);return Check(false,"could not start x86 worker")?0:1;}
 bool connected=false;for(int i=0;i<1000;i++){if(ConnectNamedPipe(pipe,nullptr)){connected=true;break;}DWORD e=GetLastError();if(e==ERROR_PIPE_CONNECTED){connected=true;break;}if(e!=ERROR_PIPE_LISTENING&&e!=ERROR_NO_DATA)break;DWORD code=STILL_ACTIVE;if(GetExitCodeProcess(pi.hProcess,&code)&&code!=STILL_ACTIVE)break;Sleep(10);}
 DWORD mode=PIPE_READMODE_BYTE|PIPE_WAIT;SetNamedPipeHandleState(pipe,&mode,nullptr,nullptr);
 bool ok=Check(connected,"worker did not connect");uint64_t id=1;
 if(ok){RequestPayload q{};q.operation=OperationGetPluginInfo;std::vector<unsigned char> out;ok=Exchange(pipe,id++,q,nullptr,0,out)&&Check(out.size()>=sizeof(PluginInfoPrefix),"metadata response too short");
  if(ok){PluginInfoPrefix x{};std::memcpy(&x,out.data(),sizeof(x));const uint32_t required=CallbackStartup|CallbackShutdown|CallbackGetBehaviour|CallbackInstallFile|CallbackReinstallFile|CallbackUninstallFile|CallbackUpdate;
   ok=Check(x.priority==37,"plugin priority mismatch")&&Check(x.major==MODLOADER_VERSION_MAJOR&&x.minor==MODLOADER_VERSION_MINOR,"plugin version mismatch")&&Check(x.version_size==5&&x.author_size>0,"plugin strings missing")&&Check((x.callback_flags&required)==required,"callback exports missing")&&Check(x.extension_count==1,"extension table missing");
   size_t ext=sizeof(x)+x.name_size+x.author_size+x.version_size;ok=ok&&Check(ext<out.size()&&std::strcmp((const char*)out.data()+ext,"dat")==0,"extension table value mismatch");
  }
 }
 if(ok)ok=Check(Simple(pipe,id,OperationStartup),"OnStartup failed");
 if(ok){std::string path="modloader\\mods\\legacy-fixture\\handled.dat";FileRecord f{};f.path_size=(uint32_t)path.size();f.mod_relative_offset=16;f.filename_offset=(uint32_t)(path.find_last_of("\\/")+1);f.extension_offset=(uint32_t)(path.find_last_of('.')+1);f.mod_id=1234;f.mod_priority=50;f.file_size=512;f.file_time=987654321;CallbackResult r{};
  ok=Check(FileCall(pipe,id,OperationGetBehaviour,f,path,r),"GetBehaviour RPC failed")&&Check(r.callback_result==MODLOADER_BEHAVIOUR_YES&&r.behaviour==0x1122334455667788ull,"GetBehaviour result mismatch");f.behaviour=r.behaviour;
  if(ok)ok=Check(FileCall(pipe,id,OperationInstallFile,f,path,r)&&r.callback_result==0,"InstallFile failed");
  if(ok)ok=Check(FileCall(pipe,id,OperationReinstallFile,f,path,r)&&r.callback_result==0,"ReinstallFile failed");
  if(ok)ok=Check(FileCall(pipe,id,OperationUninstallFile,f,path,r)&&r.callback_result==0,"UninstallFile failed");
 }
 if(ok)ok=Check(Simple(pipe,id,OperationUpdate),"Update failed");
 if(ok)ok=Check(Simple(pipe,id,OperationShutdown),"OnShutdown failed");
 FlushFileBuffers(pipe);DisconnectNamedPipe(pipe);CloseHandle(pipe);
 DWORD wait=WaitForSingleObject(pi.hProcess,10000),code=STILL_ACTIVE;if(wait==WAIT_OBJECT_0)GetExitCodeProcess(pi.hProcess,&code);else TerminateProcess(pi.hProcess,0xE1);
 CloseHandle(pi.hThread);CloseHandle(pi.hProcess);if(wait!=WAIT_OBJECT_0||code!=0)ok=Check(false,"worker did not exit cleanly");
 if(ok)std::puts("original Mod Loader x86 plugin worker integration tests passed");return ok?0:1;
}
