#define UNICODE
#define _UNICODE
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winioctl.h>
#include <commdlg.h>
#include <shlobj.h>
#include <shellapi.h>
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <climits>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>
#include "report_template.h"

static const wchar_t* VERSION=L"0.1.0-test";
struct Options { std::vector<std::wstring> roots; std::wstring output; bool hidden=false; std::wstring engine=L"auto"; };
struct Node {
 int parent=-1; std::wstring name; bool dir=false,known=true; uint64_t bytes=0;
 bool enumerated=false,hasSubtotal=false;
 uint64_t created=0,modified=0; DWORD attrs=0,error=0; std::string state="ok";
};
struct Inventory {
 std::vector<Node> nodes; std::vector<std::wstring> dirs;
 std::vector<std::string> engines; std::vector<std::string> notes;
 uint64_t files=0,folders=0,errors=0,skipped=0,hiddenSkipped=0;
 bool cancelled=false; double seconds=0; std::wstring started,finished;
};
enum class ScanPhase { reading, stopping, summarizing, writing, finished };
static std::atomic<ScanPhase> phase{ScanPhase::reading};
static bool running=false;
static std::atomic<uint64_t> progressFiles{0},progressDirs{0},progressBytes{0};
static ULONGLONG scanStartTick=0;
static HWND mainWindow,rootEdit,outEdit,hiddenCheck,statusText,cancelButton,openButton,adminButton;
static HFONT uiFont;
static std::wstring lastOutput;
static Options activeOptions;
static std::string lastFailure;
static constexpr DWORD windowStyle = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN;
static constexpr int minClientWidth = 650;
static constexpr int minClientHeight = 390;
static UINT uiDpi = USER_DEFAULT_SCREEN_DPI;

static int uiPixels(int units) {
 return MulDiv(units, uiDpi, USER_DEFAULT_SCREEN_DPI);
}
static constexpr int titleId = 112;
static constexpr int rootLabelId = 113;
static constexpr int outputLabelId = 114;
static constexpr int reportFolderId = 115;
static constexpr int clearRootsId = 116;

static bool stopRequested() {
 return phase.load(std::memory_order_relaxed) == ScanPhase::stopping;
}

static void notifyPhaseChanged() {
 if(mainWindow) PostMessageW(mainWindow, WM_APP + 2, 0, 0);
}

static std::string utf8(const std::wstring& s) {
 if(s.empty())return {}; int n=WideCharToMultiByte(CP_UTF8,0,s.data(),(int)s.size(),nullptr,0,nullptr,nullptr);
 std::string r(n,'\0');WideCharToMultiByte(CP_UTF8,0,s.data(),(int)s.size(),r.data(),n,nullptr,nullptr);return r;
}
static std::wstring wide(const std::string& s) {
 if(s.empty())return {};int n=MultiByteToWideChar(CP_UTF8,0,s.data(),(int)s.size(),nullptr,0);
 std::wstring r(n,L'\0');MultiByteToWideChar(CP_UTF8,0,s.data(),(int)s.size(),r.data(),n);return r;
}
static std::wstring errorText(DWORD code) {
 wchar_t* p=nullptr;FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER|FORMAT_MESSAGE_FROM_SYSTEM|FORMAT_MESSAGE_IGNORE_INSERTS,nullptr,code,0,(LPWSTR)&p,0,nullptr);
 std::wstring r=p?p:L"Windows error";if(p)LocalFree(p);while(!r.empty()&&(r.back()==L'\r'||r.back()==L'\n'))r.pop_back();return r+L" ("+std::to_wstring(code)+L")";
}
static std::wstring extended(const std::wstring& p){if(p.rfind(L"\\\\?\\",0)==0)return p;if(p.rfind(L"\\\\",0)==0)return L"\\\\?\\UNC\\"+p.substr(2);return L"\\\\?\\"+p;}
static std::wstring normalize(const std::wstring& path){
 std::wstring p=path;std::replace(p.begin(),p.end(),L'/',L'\\');
 if(p.rfind(L"\\\\?\\UNC\\",0)==0)p=L"\\\\"+p.substr(8);else if(p.rfind(L"\\\\?\\",0)==0)p=p.substr(4);
 DWORD n=GetFullPathNameW(p.c_str(),0,nullptr,nullptr);if(!n)throw std::runtime_error("Invalid path");std::wstring r(n,L'\0');DWORD count=GetFullPathNameW(p.c_str(),n,r.data(),nullptr);if(!count||count>=n)throw std::runtime_error("Invalid absolute path");r.resize(count);
 while(r.size()>3&&r.back()==L'\\')r.pop_back();return r;
}
static std::wstring join(const std::wstring& a,const std::wstring& b){return a+(a.empty()||a.back()!=L'\\'?L"\\":L"")+b;}
static bool equalPath(const std::wstring&a,const std::wstring&b){return CompareStringOrdinal(a.c_str(),(int)a.size(),b.c_str(),(int)b.size(),TRUE)==CSTR_EQUAL;}
static bool containsPath(const std::wstring& root,const std::wstring& p){return p.size()>=root.size()&&CompareStringOrdinal(root.c_str(),(int)root.size(),p.c_str(),(int)root.size(),TRUE)==CSTR_EQUAL&&(p.size()==root.size()||root.back()==L'\\'||p[root.size()]==L'\\');}
static uint64_t ticks(FILETIME ft){return (uint64_t(ft.dwHighDateTime)<<32)|ft.dwLowDateTime;}
static std::wstring timestamp(uint64_t value=0){
 FILETIME ft;if(value){ft.dwLowDateTime=DWORD(value);ft.dwHighDateTime=DWORD(value>>32);}else GetSystemTimeAsFileTime(&ft);
 SYSTEMTIME st;if(!FileTimeToSystemTime(&ft,&st))return L"";wchar_t b[40];swprintf(b,40,L"%04u-%02u-%02uT%02u:%02u:%02u.%03uZ",st.wYear,st.wMonth,st.wDay,st.wHour,st.wMinute,st.wSecond,st.wMilliseconds);return b;
}
static bool isAdmin(){BOOL value=FALSE;SID_IDENTIFIER_AUTHORITY nt=SECURITY_NT_AUTHORITY;PSID sid=nullptr;if(AllocateAndInitializeSid(&nt,2,SECURITY_BUILTIN_DOMAIN_RID,DOMAIN_ALIAS_RID_ADMINS,0,0,0,0,0,0,&sid)){CheckTokenMembership(nullptr,sid,&value);FreeSid(sid);}return value!=FALSE;}
static std::string json(const std::wstring& text){
 std::string s=utf8(text),r="\"";for(unsigned char c:s){switch(c){case '"':r+="\\\"";break;case '\\':r+="\\\\";break;case '\n':r+="\\n";break;case '\r':r+="\\r";break;case '\t':r+="\\t";break;case '<':r+="\\u003c";break;case '>':r+="\\u003e";break;case '&':r+="\\u0026";break;default:if(c<32){char b[7];snprintf(b,sizeof(b),"\\u%04x",c);r+=b;}else r+=char(c);}}return r+'"';
}
static std::string js(const std::string& s){return json(wide(s));}
static void writeAll(HANDLE f,const char* p,size_t count){
 while(count){
  DWORD written=0,take=DWORD(std::min<size_t>(count,1024*1024));
  if(!WriteFile(f,p,take,&written,nullptr)||written!=take)throw std::runtime_error("Cannot write report: "+utf8(errorText(GetLastError())));
  progressBytes.fetch_add(written, std::memory_order_relaxed);
  p+=written;
  count-=written;
 }
}
static void writeAll(HANDLE f,const std::string& s){writeAll(f,s.data(),s.size());}
static int addNode(Inventory& inv,Node node,const std::wstring& path){int id=(int)inv.nodes.size();if(id==INT_MAX)throw std::runtime_error("Too many records");if(node.dir){inv.folders++;progressDirs=inv.folders;}else{inv.files++;progressFiles=inv.files;}inv.dirs.push_back(node.dir?path:L"");inv.nodes.push_back(std::move(node));return id;}
static bool excludedOutput(const std::wstring& path,const Options& o){return equalPath(path,o.output)||equalPath(path,o.output+L".tmp");}
static bool linkDirectory(DWORD attrs,DWORD tag){return (attrs&FILE_ATTRIBUTE_DIRECTORY)&&(attrs&FILE_ATTRIBUTE_REPARSE_POINT)&&(tag&0x20000000);}
static void setMetadata(Node& n,const WIN32_FIND_DATAW& f){n.attrs=f.dwFileAttributes;n.created=ticks(f.ftCreationTime);n.modified=ticks(f.ftLastWriteTime);if(!n.dir){n.bytes=(uint64_t(f.nFileSizeHigh)<<32)|f.nFileSizeLow;n.known=true;}if(n.state=="metadata_pending")n.state="ok";}
static bool rootMetadata(const std::wstring& path,Node& n){
 HANDLE h=CreateFileW(extended(path).c_str(),FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
 if(h==INVALID_HANDLE_VALUE)return false;BY_HANDLE_FILE_INFORMATION b{};bool ok=GetFileInformationByHandle(h,&b);CloseHandle(h);if(ok){n.attrs=b.dwFileAttributes;n.created=ticks(b.ftCreationTime);n.modified=ticks(b.ftLastWriteTime);}return ok;
}

// Each directory is enumerated once in a buffered native query. This obtains
// actual lengths/CreationTime/LastWriteTime and preserves hard-link names.
static void enumerateDirectory(Inventory& inv,int id,const Options& o,std::unordered_map<std::wstring,int>* existing=nullptr){
 const std::wstring path=inv.dirs[id];
 WIN32_FIND_DATAW f{};std::wstring pattern=join(extended(path),L"*");
 HANDLE h=FindFirstFileExW(pattern.c_str(),FindExInfoBasic,&f,FindExSearchNameMatch,nullptr,FIND_FIRST_EX_LARGE_FETCH);
 if(h==INVALID_HANDLE_VALUE&&GetLastError()==ERROR_INVALID_PARAMETER)h=FindFirstFileExW(pattern.c_str(),FindExInfoBasic,&f,FindExSearchNameMatch,nullptr,0);
 if(h==INVALID_HANDLE_VALUE){
  const DWORD e=GetLastError();
  if(e==ERROR_FILE_NOT_FOUND) inv.nodes[id].enumerated=true;
  else {inv.nodes[id].error=e;inv.nodes[id].state="unreadable";inv.errors++;}
  return;
 }
 DWORD endError=ERROR_SUCCESS;
 do{
  if(stopRequested())break;
  std::wstring name=f.cFileName;if(name==L"."||name==L"..")continue;
  const std::wstring full=join(path,name);if(excludedOutput(full,o))continue;
  if(!o.hidden&&(f.dwFileAttributes&FILE_ATTRIBUTE_HIDDEN)){inv.hiddenSkipped++;continue;}
  bool dir=(f.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY)!=0;int found=-1;
  if(existing){auto it=existing->find(name);if(it!=existing->end()&&inv.nodes[it->second].dir==dir)found=it->second;}
  if(found<0){Node node;node.parent=id;node.name=name;node.dir=dir;setMetadata(node,f);found=addNode(inv,std::move(node),full);if(existing)(*existing)[name]=found;}
  else setMetadata(inv.nodes[found],f);
  if(linkDirectory(f.dwFileAttributes,f.dwReserved0)){inv.nodes[found].state="link_not_followed";inv.skipped++;}
 }while(FindNextFileW(h,&f)||(endError=GetLastError(),false));
 FindClose(h);
 if(endError==ERROR_NO_MORE_FILES) inv.nodes[id].enumerated=true;
 else if(endError!=ERROR_SUCCESS){inv.nodes[id].error=endError;inv.nodes[id].state="enumeration_incomplete";inv.errors++;}
}

struct MftRecord {uint64_t frn,parent;DWORD attrs;std::wstring name;};
static bool readMft(const std::wstring& root,std::vector<MftRecord>& records,std::string& reason){
 std::wstring volume=L"\\\\.\\"+root.substr(0,2);HANDLE h=CreateFileW(volume.c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,0,nullptr);
 if(h==INVALID_HANDLE_VALUE){reason="MFT volume access: "+utf8(errorText(GetLastError()));return false;}
 struct EnumInput{uint64_t start;int64_t low,high;} input{0,0,INT64_MAX};
 std::vector<unsigned char> buffer(1024*1024);bool ok=true;
 while(!stopRequested()){
  DWORD got=0;if(!DeviceIoControl(h,FSCTL_ENUM_USN_DATA,&input,sizeof(input),buffer.data(),(DWORD)buffer.size(),&got,nullptr)){
   DWORD e=GetLastError();if(e!=ERROR_HANDLE_EOF){reason="MFT enumeration: "+utf8(errorText(e));ok=false;}break;
  }
  if(got<8){reason="Truncated MFT response";ok=false;break;}uint64_t next;memcpy(&next,buffer.data(),8);
  size_t offset=8;while(offset+8<=got){
   DWORD length;WORD major;memcpy(&length,buffer.data()+offset,4);memcpy(&major,buffer.data()+offset+4,2);
   if(length<60||offset+length>got||major!=2){reason="Unsupported or malformed USN record";ok=false;break;}
   const auto* p=buffer.data()+offset;MftRecord record;WORD nameLength,nameOffset;
   memcpy(&record.frn,p+8,8);memcpy(&record.parent,p+16,8);memcpy(&record.attrs,p+52,4);memcpy(&nameLength,p+56,2);memcpy(&nameOffset,p+58,2);
   if(nameOffset<60||nameOffset+nameLength>length||nameLength%2){reason="Malformed MFT name";ok=false;break;}
   record.name.resize(nameLength/2);memcpy(record.name.data(),p+nameOffset,nameLength);records.push_back(std::move(record));offset+=length;
  }
  if(!ok)break;if(next<=input.start){reason="Non-advancing MFT cursor";ok=false;break;}input.start=next;
 }
 CloseHandle(h);return ok;
}
static bool scanMft(Inventory& inv,const Options& o,const std::wstring& root,std::string& reason){
 std::vector<MftRecord> records;if(!readMft(root,records,reason))return false;
 if(stopRequested())return true;
 std::unordered_map<uint64_t,size_t> index;index.reserve(records.size());for(size_t i=0;i<records.size();i++)index[records[i].frn]=i;
 // Low 48 bits are the MFT record number; record 5 is the volume root.
 uint64_t rootFrn=0;for(auto&r:records)if((r.frn&0x0000ffffffffffffULL)==5&&(r.attrs&FILE_ATTRIBUTE_DIRECTORY)){rootFrn=r.frn;break;}
 if(!rootFrn){reason="MFT root missing";return false;}
 Node rn;rn.dir=true;rn.name=root;rootMetadata(root,rn);int rootId=addNode(inv,std::move(rn),root);
 std::unordered_map<uint64_t,int> ids;ids[rootFrn]=rootId;
 std::vector<int> states(records.size(),0);
 std::function<int(size_t,int)> resolve=[&](size_t i,int depth)->int{
  const MftRecord& r=records[i];auto present=ids.find(r.frn);if(present!=ids.end())return present->second;
  if(depth>1024||states[i]==1){inv.errors++;states[i]=2;return ids[r.frn]=-1;}
  if(states[i]==2)return -1;states[i]=1;
  if(!o.hidden&&(r.attrs&FILE_ATTRIBUTE_HIDDEN)){inv.hiddenSkipped++;states[i]=2;return ids[r.frn]=-1;}
  auto parent=index.find(r.parent);int pid=parent==index.end()?-1:resolve(parent->second,depth+1);
  if(parent==index.end()){inv.errors++;inv.notes.push_back("MFT parent not found: "+utf8(r.name));}
  if(pid<0||!inv.nodes[pid].dir||inv.nodes[pid].state=="link_not_followed"||inv.nodes[pid].state=="reparse_unverified"){states[i]=2;return ids[r.frn]=-1;}
  std::wstring full=join(inv.dirs[pid],r.name);if(excludedOutput(full,o)){states[i]=2;return ids[r.frn]=-1;}
  Node n;n.parent=pid;n.name=r.name;n.dir=(r.attrs&FILE_ATTRIBUTE_DIRECTORY)!=0;n.attrs=r.attrs;n.known=n.dir;n.state="metadata_pending";
  if(n.dir&&(n.attrs&FILE_ATTRIBUTE_REPARSE_POINT)){
   WIN32_FIND_DATAW f{};HANDLE h=FindFirstFileW(extended(full).c_str(),&f);if(h!=INVALID_HANDLE_VALUE){FindClose(h);if(linkDirectory(f.dwFileAttributes,f.dwReserved0)){n.state="link_not_followed";inv.skipped++;}}
   else {n.state="reparse_unverified";n.error=GetLastError();inv.skipped++;}
  }
  int id=addNode(inv,std::move(n),full);ids[r.frn]=id;states[i]=2;return id;
 };
 for(size_t i=0;i<records.size()&&!stopRequested();i++)resolve(i,0);
 records.clear();index.clear();ids.clear();states.clear();
 std::unordered_map<int,std::unordered_map<std::wstring,int>> children;
 for(size_t i=rootId+1;i<inv.nodes.size();i++)children[inv.nodes[i].parent][inv.nodes[i].name]=(int)i;
 for(size_t i=rootId;i<inv.nodes.size()&&!stopRequested();i++)if(inv.nodes[i].dir&&inv.nodes[i].state!="link_not_followed"&&inv.nodes[i].state!="reparse_unverified")enumerateDirectory(inv,(int)i,o,&children[(int)i]);
 for(size_t i=rootId;i<inv.nodes.size();i++)if(inv.nodes[i].state=="metadata_pending"){inv.nodes[i].state="metadata_unavailable";inv.errors++;}
 return true;
}
static void scanDirectory(Inventory& inv,const Options& o,const std::wstring& root){
 Node n;n.dir=true;n.name=root;if(!rootMetadata(root,n)){n.error=GetLastError();n.state="unreadable";inv.errors++;}int first=addNode(inv,std::move(n),root);
 // Selected root junctions are rejected rather than silently traversed.
 if(inv.nodes[first].attrs&FILE_ATTRIBUTE_REPARSE_POINT){WIN32_FIND_DATAW f{};HANDLE h=FindFirstFileW(extended(root).c_str(),&f);if(h!=INVALID_HANDLE_VALUE){FindClose(h);if(linkDirectory(f.dwFileAttributes,f.dwReserved0)){inv.nodes[first].state="link_not_followed";inv.skipped++;return;}}}
 for(size_t i=first;i<inv.nodes.size()&&!stopRequested();i++)if(inv.nodes[i].dir&&inv.nodes[i].state!="link_not_followed")enumerateDirectory(inv,(int)i,o);
}
static void cleanOptions(Options& o){
 o.output=normalize(o.output);std::vector<std::wstring> roots;
 for(auto raw:o.roots){auto p=normalize(raw);DWORD a=GetFileAttributesW(extended(p).c_str());if(a==INVALID_FILE_ATTRIBUTES||!(a&FILE_ATTRIBUTE_DIRECTORY))throw std::runtime_error("Not an accessible directory: "+utf8(p));
  bool covered=false;for(const auto&r:roots)if(containsPath(r,p)){covered=true;break;}if(covered)continue;
  roots.erase(std::remove_if(roots.begin(),roots.end(),[&](const auto&r){return containsPath(p,r);}),roots.end());roots.push_back(p);
 }
 if(roots.empty())throw std::runtime_error("Select at least one directory");o.roots=std::move(roots);
 if(o.engine!=L"auto"&&o.engine!=L"directory"&&o.engine!=L"mft")throw std::runtime_error("Unknown engine");
}
static Inventory scan(Options o){
 cleanOptions(o);Inventory inv;inv.started=timestamp();ULONGLONG start=GetTickCount64();
 for(const auto&root:o.roots){if(stopRequested())break;
  bool volume=root.size()==3&&root[1]==L':'&&root[2]==L'\\';wchar_t fs[40]{};bool ntfs=volume&&GetVolumeInformationW(root.c_str(),nullptr,0,nullptr,nullptr,nullptr,fs,40)&&_wcsicmp(fs,L"NTFS")==0;
  std::string reason;bool used=false;
  if(o.engine!=L"directory"&&ntfs&&isAdmin())used=scanMft(inv,o,root,reason);
  else if(o.engine==L"mft")reason="MFT requires a full NTFS volume and administrator access";
  if(!used){if(reason.empty())reason=volume?"No elevated NTFS access; native directory enumeration":"Selected folder: native buffered directory enumeration";inv.notes.push_back(utf8(root)+": "+reason);scanDirectory(inv,o,root);}
  inv.engines.push_back(utf8(root)+": "+(used?"MFT + buffered metadata":"Win32 buffered directory"));
 }
 inv.cancelled=phase.exchange(ScanPhase::summarizing)==ScanPhase::stopping;
 notifyPhaseChanged();
 for(auto& n:inv.nodes){
  if(n.dir){
   n.bytes=0;
   n.known=n.enumerated && n.state=="ok";
   n.hasSubtotal=n.enumerated;
  }
 }
 // Children follow their parents in both scan engines.
 for(size_t i=inv.nodes.size();i-->0;){
  const auto& child=inv.nodes[i];
  if(child.parent<0)continue;
  auto& parent=inv.nodes[child.parent];
  if(child.dir ? child.hasSubtotal : child.known){
   parent.bytes+=child.bytes;
   parent.hasSubtotal=true;
  }
  if(!child.known || child.state!="ok")parent.known=false;
 }
 inv.seconds=(GetTickCount64()-start)/1000.0;inv.finished=timestamp();return inv;
}
static std::wstring fullPath(const Inventory& inv,int id){const auto&n=inv.nodes[id];return n.dir?inv.dirs[id]:join(inv.dirs[n.parent],n.name);}
static std::wstring reportName(const wchar_t* prefix){
 SYSTEMTIME now{};
 GetLocalTime(&now);
 wchar_t stamp[32];
 swprintf(stamp, 32, L"%04u%02u%02u-%02u%02u%02u-%03u", now.wYear, now.wMonth, now.wDay,
          now.wHour, now.wMinute, now.wSecond, now.wMilliseconds);
 return std::wstring(prefix) + stamp + L"-" + std::to_wstring(GetCurrentProcessId()) + L".html";
}
static std::wstring saveReport(const Inventory& inv,const Options& o,bool allowAlternate=false){
 phase=ScanPhase::writing;
 notifyPhaseChanged();
 const std::wstring tmp=o.output+L".tmp";HANDLE f=CreateFileW(extended(tmp).c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
 if(f==INVALID_HANDLE_VALUE){
  const DWORD error = GetLastError();
  throw std::runtime_error(utf8(L"无法创建临时报告，请选择一个可写目录或新的文件名。\n" + tmp + L"\n" + errorText(error)));
 }
 try{
  writeAll(f,REPORT_HEAD,sizeof(REPORT_HEAD)-1);
  writeAll(f,"{\"version\":\"0.1.0-test\",\"unknownDirectorySizeIsNull\":true,\"started\":"+json(inv.started)+",\"finished\":"+json(inv.finished)+",\"seconds\":"+std::to_string(inv.seconds)+",\"hidden\":"+(o.hidden?"true":"false")+",\"cancelled\":"+(inv.cancelled?"true":"false")+",\"errors\":"+std::to_string(inv.errors)+",\"skipped\":"+std::to_string(inv.skipped)+",\"hiddenSkipped\":"+std::to_string(inv.hiddenSkipped)+",\"engines\":[");
  for(size_t i=0;i<inv.engines.size();i++){if(i)writeAll(f,",");writeAll(f,js(inv.engines[i]));}writeAll(f,"],\"notes\":[");
  for(size_t i=0;i<inv.notes.size();i++){if(i)writeAll(f,",");writeAll(f,js(inv.notes[i]));}writeAll(f,"],\"nodes\":[");
  std::string buffer;buffer.reserve(1024*1024);
  for(size_t i=0;i<inv.nodes.size();i++){
   const auto&n=inv.nodes[i];if(i)buffer+=',';
   buffer+='['+std::to_string(n.parent)+','+json(n.name)+','+(n.dir?"true":"false")+',';
   const bool hasSize = n.dir ? n.hasSubtotal : n.known;
   buffer+=hasSize?'"'+std::to_string(n.bytes)+'"':"null";buffer+=',';
   buffer+=n.created?json(timestamp(n.created)):"null";buffer+=',';buffer+=n.modified?json(timestamp(n.modified)):"null";
   buffer+=','+std::to_string(n.attrs)+','+js(n.state)+','+std::to_string(n.error)+','+(n.known?"true":"false")+']';
   if(buffer.size()>512*1024){writeAll(f,buffer);buffer.clear();}
  }
  writeAll(f,buffer);writeAll(f,"]}");writeAll(f,REPORT_TAIL,sizeof(REPORT_TAIL)-1);
  if(!FlushFileBuffers(f))throw std::runtime_error("Report flush failed");CloseHandle(f);f=INVALID_HANDLE_VALUE;
 }catch(...){if(f!=INVALID_HANDLE_VALUE)CloseHandle(f);throw;}
 const auto source = extended(tmp);
 if(MoveFileExW(source.c_str(), extended(o.output).c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return o.output;
 const DWORD error = GetLastError();
 if(allowAlternate) {
  const auto alternate = o.output.substr(0, o.output.find_last_of(L'\\') + 1) + reportName(L"DiskInventory-recovered-");
  if(MoveFileExW(source.c_str(), extended(alternate).c_str(), MOVEFILE_WRITE_THROUGH)) return alternate;
 }
 throw std::runtime_error(utf8(L"无法将临时报告改名为指定的 HTML 文件。\n" + errorText(error) +
   L"\n已写好的报告文件：" + tmp +
   L"\n请将它复制到可写目录，然后去掉副本文件名末尾的 .tmp。"));
}
static std::wstring editText(HWND h){int len=GetWindowTextLengthW(h);std::wstring s(len+1,L'\0');GetWindowTextW(h,s.data(),len+1);s.resize(len);return s;}
static void addRoots(Options& o,const std::wstring& text){size_t pos=0;while(pos<text.size()){size_t end=text.find(L'\n',pos);auto part=text.substr(pos,end==std::wstring::npos?end:end-pos);if(!part.empty()&&part.back()==L'\r')part.pop_back();if(!part.empty())o.roots.push_back(part);if(end==std::wstring::npos)break;pos=end+1;}}
static std::wstring defaultOutput(bool gui){
 wchar_t dir[32768]{};
 if(gui && SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_PERSONAL, nullptr, SHGFP_TYPE_CURRENT, dir)))
  return join(dir, reportName(L"DiskInventory-"));
 const DWORD length = GetModuleFileNameW(nullptr, dir, 32768);
 const std::wstring exe(dir, length);
 return join(exe.substr(0, exe.find_last_of(L'\\')), reportName(L"DiskInventory-"));
}
static DWORD WINAPI scanThread(void*){
 bool partial=false;
 try{
  Inventory inv=scan(activeOptions);
  partial=inv.cancelled;
  lastOutput=saveReport(inv,activeOptions,true);
  lastFailure.clear();
 }catch(const std::exception& e){lastFailure=e.what();}
 phase.store(ScanPhase::finished,std::memory_order_release);
 PostMessageW(mainWindow,WM_APP+1,partial,0);
 return 0;
}
static HWND control(const wchar_t* cls, const wchar_t* text, DWORD style, int id) {
 HWND child = CreateWindowExW(wcscmp(cls, L"EDIT") == 0 ? WS_EX_CLIENTEDGE : 0,
     cls, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0,
     mainWindow, (HMENU)(INT_PTR)id, GetModuleHandleW(nullptr), nullptr);
 SendMessageW(child, WM_SETFONT, (WPARAM)uiFont, TRUE);
 return child;
}

static void appendScanFolders(const std::vector<std::wstring>& paths) {
 std::wstring text = editText(rootEdit);
 Options listed;
 addRoots(listed, text);
 for(auto& path : listed.roots) {
  try { path = normalize(path); }
  catch(const std::runtime_error&) { /* Leave manually entered paths for scan validation. */ }
 }
 size_t added = 0;
 for(const auto& path : paths) {
  const auto normalized = normalize(path);
  const DWORD attrs = GetFileAttributesW(extended(normalized).c_str());
  if(attrs == INVALID_FILE_ATTRIBUTES || !(attrs & FILE_ATTRIBUTE_DIRECTORY)) continue;
  const auto samePath = [&normalized](const std::wstring& old) { return equalPath(old, normalized); };
  if(std::any_of(listed.roots.begin(), listed.roots.end(), samePath)) continue;
  if(!text.empty() && text.back() != L'\n') text += L"\r\n";
  text += normalized;
  listed.roots.push_back(normalized);
  ++added;
 }
 if(added) {
  SetWindowTextW(rootEdit, text.c_str());
  SetWindowTextW(statusText, (L"已添加 " + std::to_wstring(added) + L" 个扫描目录。").c_str());
 } else {
  SetWindowTextW(statusText, L"没有新增目录。请选择或拖入文件夹。");
 }
}

static void layoutWindow(HWND window) {
 RECT client{};
 GetClientRect(window, &client);
 const int width = client.right;
 const int height = client.bottom;
 const int margin = uiPixels(20);
 const int right = width - margin;
 const int sideButtonWidth = uiPixels(166);
 const int sideButtonX = right - sideButtonWidth;
 const int editWidth = sideButtonX - margin - uiPixels(12);
 const int pathsY = uiPixels(84);
 const int statusY = height - uiPixels(64);
 const int actionsY = statusY - uiPixels(49);
 const int outputY = actionsY - uiPixels(48);
 const int optionsY = outputY - uiPixels(65);
 const int pathsHeight = optionsY - pathsY - uiPixels(10);

 auto place = [window](int id, int x, int y, int w, int h) {
  SetWindowPos(GetDlgItem(window, id), nullptr, x, y, w, h,
               SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOREDRAW);
 };
 place(titleId, margin, uiPixels(16), right - margin, uiPixels(30));
 place(rootLabelId, margin, uiPixels(51), editWidth, uiPixels(30));
 place(clearRootsId, sideButtonX, uiPixels(46), sideButtonWidth, uiPixels(32));
 place(101, margin, pathsY, editWidth, pathsHeight);
 place(102, sideButtonX, pathsY, sideButtonWidth, uiPixels(35));
 place(103, sideButtonX, pathsY + uiPixels(41), sideButtonWidth, uiPixels(35));
 place(104, margin, optionsY, uiPixels(310), uiPixels(34));
 place(105, right - uiPixels(206), optionsY, uiPixels(206), uiPixels(34));
 place(outputLabelId, margin, outputY - uiPixels(29), right - margin, uiPixels(27));
 place(106, margin, outputY + uiPixels(1), editWidth, uiPixels(34));
 place(107, sideButtonX, outputY, sideButtonWidth, uiPixels(36));
 place(108, margin, actionsY, uiPixels(212), uiPixels(40));
 place(109, margin + uiPixels(224), actionsY, uiPixels(110), uiPixels(40));
 place(110, margin + uiPixels(346), actionsY, uiPixels(110), uiPixels(40));
 place(reportFolderId, margin + uiPixels(468), actionsY, uiPixels(142), uiPixels(40));
 place(111, margin, statusY, right - margin, uiPixels(52));

 // Erase the old positions as well as repainting the controls at their new positions.
 RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN);
}

static void setScanControls(HWND window, bool busy, bool reportAvailable) {
 for(int id : {101, 102, 103, 104, 106, 107, 108, clearRootsId}) {
  EnableWindow(GetDlgItem(window, id), !busy);
 }
 EnableWindow(adminButton, !busy && !isAdmin());
 EnableWindow(cancelButton, busy);
 EnableWindow(openButton, !busy && reportAvailable);
 EnableWindow(GetDlgItem(window, reportFolderId), !busy && reportAvailable);
 const bool emphasizeOpen=!busy && reportAvailable;
 SendMessageW(GetDlgItem(window,108),BM_SETSTYLE,emphasizeOpen?BS_PUSHBUTTON:BS_DEFPUSHBUTTON,TRUE);
 SendMessageW(openButton,BM_SETSTYLE,emphasizeOpen?BS_DEFPUSHBUTTON:BS_PUSHBUTTON,TRUE);
 DragAcceptFiles(window, !busy);
}

static void showProgress() {
 const auto current=phase.load();
 std::wstring text;
 switch(current){
  case ScanPhase::reading:
   text=L"正在读取文件信息，已找到 "+std::to_wstring(progressFiles.load())+
        L" 个文件、"+std::to_wstring(progressDirs.load())+L" 个文件夹";
   break;
  case ScanPhase::stopping:
   text=L"正在停止读取，随后保存已扫描的记录";
   break;
  case ScanPhase::summarizing:
   text=L"正在统计目录大小";
   break;
  case ScanPhase::writing: {
   const uint64_t tenths=progressBytes.load()/100000;
   text=L"正在写入报告，已写入 "+std::to_wstring(tenths/10)+L"."+std::to_wstring(tenths%10)+L" MB";
   break;
  }
  case ScanPhase::finished:
   return;
 }
 EnableWindow(cancelButton,current==ScanPhase::reading);
 text+=L"  ·  已用 "+std::to_wstring((GetTickCount64()-scanStartTick)/1000)+L" 秒";
 SetWindowTextW(statusText,text.c_str());
}

static void requestStopReading() {
 ScanPhase expected=ScanPhase::reading;
 phase.compare_exchange_strong(expected,ScanPhase::stopping);
 showProgress();
}

static LRESULT CALLBACK windowProc(HWND h,UINT msg,WPARAM wp,LPARAM lp){
 if(msg==WM_CREATE){mainWindow=h;uiFont=CreateFontW(-uiPixels(20),0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,CLEARTYPE_QUALITY,DEFAULT_PITCH,L"Microsoft YaHei UI");
  control(L"STATIC", L"磁盘文件清单  0.1 测试版", 0, titleId);
  control(L"STATIC", L"扫描路径（每行一个，也可拖入文件夹）", 0, rootLabelId);
  control(L"BUTTON", L"清空路径", WS_TABSTOP, clearRootsId);
  rootEdit = control(L"EDIT", L"", ES_MULTILINE | ES_AUTOVSCROLL | WS_VSCROLL | WS_TABSTOP, 101);
  control(L"BUTTON", L"添加文件夹…", WS_TABSTOP, 102);
  control(L"BUTTON", L"全部本地磁盘", WS_TABSTOP, 103);
  hiddenCheck = control(L"BUTTON", L"包含隐藏文件和文件夹", BS_AUTOCHECKBOX | WS_TABSTOP, 104);
  adminButton = control(L"BUTTON", isAdmin() ? L"当前已是管理员" : L"以管理员重启…", WS_TABSTOP, 105);
  if(isAdmin()) EnableWindow(adminButton, FALSE);
  control(L"STATIC", L"离线 HTML 输出位置", 0, outputLabelId);
  outEdit = control(L"EDIT", L"", ES_AUTOHSCROLL | WS_TABSTOP, 106);
  control(L"BUTTON", L"另存为…", WS_TABSTOP, 107);
  control(L"BUTTON", L"开始扫描并生成报告", WS_TABSTOP | BS_DEFPUSHBUTTON, 108);
  cancelButton = control(L"BUTTON", L"取消扫描", WS_TABSTOP, 109);
  openButton = control(L"BUTTON", L"打开报告", WS_TABSTOP, 110);
  HWND reportFolder = control(L"BUTTON", L"打开报告目录", WS_TABSTOP, reportFolderId);
  EnableWindow(cancelButton, FALSE);
  EnableWindow(openButton, FALSE);
  EnableWindow(reportFolder, FALSE);
  statusText = control(L"STATIC", L"请选择路径。仅采集元数据，不读取文件正文。", 0, 111);
  layoutWindow(h);
  DragAcceptFiles(h, TRUE);
  SetTimer(h, 1, 250, nullptr);
  return 0;
 }
 if(msg == WM_GETMINMAXINFO) {
  RECT minimum{0, 0, uiPixels(minClientWidth), uiPixels(minClientHeight)};
  AdjustWindowRectEx(&minimum, windowStyle, FALSE, 0);
  auto* limits = reinterpret_cast<MINMAXINFO*>(lp);
  limits->ptMinTrackSize.x = minimum.right - minimum.left;
  limits->ptMinTrackSize.y = minimum.bottom - minimum.top;
  return 0;
 }
 if(msg == WM_SIZE) {
  if(wp != SIZE_MINIMIZED) layoutWindow(h);
  return 0;
 }
 if(msg == WM_DROPFILES) {
  HDROP drop = reinterpret_cast<HDROP>(wp);
  if(!running) {
   try {
    std::vector<std::wstring> paths;
    const UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
    for(UINT i = 0; i < count; ++i) {
     const UINT length = DragQueryFileW(drop, i, nullptr, 0);
     if(!length) continue;
     std::wstring path(length + 1, L'\0');
     const UINT copied = DragQueryFileW(drop, i, path.data(), length + 1);
     if(copied) {
      path.resize(copied);
      paths.push_back(std::move(path));
     }
    }
    appendScanFolders(paths);
   } catch(const std::exception&) {
    SetWindowTextW(statusText, L"无法读取拖入的文件夹路径。");
   }
  }
  DragFinish(drop);
  return 0;
 }
 if((msg==WM_TIMER || msg==WM_APP+2) && running){showProgress();return 0;}
 if(msg == WM_APP + 1) {
  if(!running || phase.load(std::memory_order_acquire)!=ScanPhase::finished)return 0;
  running=false;
  setScanControls(h, false, lastFailure.empty());
  if(lastFailure.empty()) {
   const bool alternate = !equalPath(lastOutput, activeOptions.output);
   if(alternate) SetWindowTextW(outEdit, lastOutput.c_str());
   const std::wstring saved=wp ? L"已保存取消前的部分报告" : L"报告已生成";
   const auto ms=GetTickCount64()-scanStartTick;
   const auto elapsed=ms<1000 ? std::to_wstring(ms)+L" 毫秒" :
      std::to_wstring(ms/1000)+L"."+std::to_wstring(ms/100%10)+L" 秒";
   SetWindowTextW(statusText,(saved+L"（总耗时 "+elapsed+L"）"+
       (alternate ? L"，已改名另存：" : L"：")+lastOutput).c_str());
   if(GetActiveWindow()==h) SetFocus(openButton);
  } else {
   SetWindowTextW(statusText, L"生成失败；详细信息见提示。");
   MessageBoxW(h, wide(lastFailure).c_str(), L"扫描或写入失败", MB_OK | MB_ICONERROR);
  }
  return 0;
 }
 if(msg==WM_COMMAND){int id=LOWORD(wp);
  if(running&&id!=109)return 0;
  if(id == 102) {
   BROWSEINFOW browse{};
   browse.hwndOwner = h;
   browse.lpszTitle = L"添加扫描文件夹或磁盘";
   browse.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
   PIDLIST_ABSOLUTE selected = SHBrowseForFolderW(&browse);
   if(selected) {
    wchar_t path[MAX_PATH];
    const BOOL found = SHGetPathFromIDListW(selected, path);
    CoTaskMemFree(selected);
    if(found) {
     try { appendScanFolders({path}); }
     catch(const std::exception&) { SetWindowTextW(statusText, L"无法添加所选文件夹。"); }
    }
   }
  }
  if(id == clearRootsId) {
   SetWindowTextW(rootEdit, L"");
   SetFocus(rootEdit);
   SetWindowTextW(statusText, L"扫描路径已清空。");
  }
  if(id==103){std::wstring roots;DWORD bits=GetLogicalDrives();for(int i=0;i<26;i++)if(bits&(1u<<i)){std::wstring p;p+=wchar_t(L'A'+i);p+=L":\\";if(GetDriveTypeW(p.c_str())==DRIVE_FIXED){if(!roots.empty())roots+=L"\r\n";roots+=p;}}SetWindowTextW(rootEdit,roots.c_str());}
  if(id==105){std::wstring exe(32768,L'\0');exe.resize(GetModuleFileNameW(nullptr,exe.data(),(DWORD)exe.size()));std::wstring args=L"--gui";Options saved;addRoots(saved,editText(rootEdit));for(const auto&r:saved.roots)args+=L" --root \""+r+(r.back()==L'\\'?L"\\":L"")+L"\"";args+=L" --output \""+editText(outEdit)+L"\"";if(SendMessageW(hiddenCheck,BM_GETCHECK,0,0)==BST_CHECKED)args+=L" --include-hidden";auto result=(INT_PTR)ShellExecuteW(h,L"runas",exe.c_str(),args.c_str(),nullptr,SW_SHOWNORMAL);if(result>32)DestroyWindow(h);else SetWindowTextW(statusText,L"未提权，仍可直接开始普通扫描。");}
  if(id==107){wchar_t path[32768]{};auto text=editText(outEdit);wcsncpy(path,text.c_str(),32767);OPENFILENAMEW of{};of.lStructSize=sizeof(of);of.hwndOwner=h;of.lpstrFilter=L"离线 HTML 报告\0*.html\0\0";of.lpstrFile=path;of.nMaxFile=32768;of.lpstrDefExt=L"html";of.Flags=OFN_OVERWRITEPROMPT|OFN_NOCHANGEDIR;if(GetSaveFileNameW(&of))SetWindowTextW(outEdit,path);}
  if(id == 108) {
   try {
    activeOptions = Options{};
    addRoots(activeOptions, editText(rootEdit));
    activeOptions.output = editText(outEdit);
    activeOptions.hidden = SendMessageW(hiddenCheck, BM_GETCHECK, 0, 0) == BST_CHECKED;
    if(activeOptions.output.empty()) throw std::runtime_error(utf8(L"请选择报告保存位置。"));
    cleanOptions(activeOptions);
    const auto separator = activeOptions.output.find_last_of(L'\\');
    const auto parent = normalize(activeOptions.output.substr(0, separator + 1));
    const DWORD parentAttrs = GetFileAttributesW(extended(parent).c_str());
    // GetFileAttributesW cannot query the root of a UNC share directly.
    const bool shareRoot = parent.rfind(L"\\\\", 0) == 0 &&
                           std::count(parent.begin() + 2, parent.end(), L'\\') == 1;
    if(!shareRoot && (parentAttrs == INVALID_FILE_ATTRIBUTES || !(parentAttrs & FILE_ATTRIBUTE_DIRECTORY)))
     throw std::runtime_error(utf8(L"报告保存目录无法访问，请点「另存为」选择其他目录。\n" + parent));
    const auto tmp = activeOptions.output + L".tmp";
    if(GetFileAttributesW(extended(tmp).c_str()) != INVALID_FILE_ATTRIBUTES)
     throw std::runtime_error(utf8(L"发现已有临时报告，请点「另存为」换一个文件名。\n" + tmp));
    const DWORD targetAttrs = GetFileAttributesW(extended(activeOptions.output).c_str());
    if(targetAttrs != INVALID_FILE_ATTRIBUTES && (targetAttrs & FILE_ATTRIBUTE_DIRECTORY))
     throw std::runtime_error(utf8(L"报告文件名与已有文件夹重名，请点「另存为」换一个文件名。"));
    if(targetAttrs != INVALID_FILE_ATTRIBUTES &&
       MessageBoxW(h, L"输出报告已经存在，是否覆盖？", L"覆盖报告", MB_YESNO | MB_ICONQUESTION) != IDYES) return 0;
    phase = ScanPhase::reading;
    progressFiles = 0;
    progressDirs = 0;
    progressBytes = 0;
    scanStartTick=GetTickCount64();
    running = true;
    setScanControls(h, true, false);
    showProgress();
    HANDLE worker = CreateThread(nullptr, 0, scanThread, nullptr, 0, nullptr);
    if(!worker) {
     running = false;
     setScanControls(h, false, !lastOutput.empty());
     throw std::runtime_error("Cannot start scan thread");
    }
    CloseHandle(worker);
   } catch(const std::exception& e) {
    MessageBoxW(h, wide(e.what()).c_str(), L"无法开始", MB_OK | MB_ICONERROR);
   }
  }
  if(id==109 && running)requestStopReading();
  if(id==110&&!lastOutput.empty())ShellExecuteW(h,L"open",lastOutput.c_str(),nullptr,nullptr,SW_SHOWNORMAL);
  if(id == reportFolderId && !lastOutput.empty()) {
   const auto folder = lastOutput.substr(0, lastOutput.find_last_of(L'\\') + 1);
   const auto result = reinterpret_cast<INT_PTR>(ShellExecuteW(h, L"open", folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL));
   if(result <= 32) SetWindowTextW(statusText, L"无法打开报告所在目录。");
  }
  return 0;
 }
 if(msg==WM_CLOSE){if(running){requestStopReading();return 0;}DestroyWindow(h);return 0;}
 if(msg==WM_DESTROY){KillTimer(h,1);if(uiFont)DeleteObject(uiFont);PostQuitMessage(0);return 0;}return DefWindowProcW(h,msg,wp,lp);
}
static void logLine(const std::wstring&s){HANDLE h=GetStdHandle(STD_OUTPUT_HANDLE);if(h&&h!=INVALID_HANDLE_VALUE){DWORD n;auto a=utf8(s+L"\r\n");WriteFile(h,a.data(),(DWORD)a.size(),&n,nullptr);}}
int WINAPI wWinMain(HINSTANCE instance,HINSTANCE,PWSTR,int show){
 SetErrorMode(SEM_FAILCRITICALERRORS|SEM_NOOPENFILEERRORBOX);int argc=0;LPWSTR* argv=CommandLineToArgvW(GetCommandLineW(),&argc);Options o;bool gui=argc==1;
 try{
  for(int i=1;i<argc;i++){std::wstring a=argv[i];if(a==L"--gui")gui=true;else if(a==L"--include-hidden")o.hidden=true;else if((a==L"--root"||a==L"--output"||a==L"--engine")&&i+1<argc){auto value=std::wstring(argv[++i]);if(a==L"--root")o.roots.push_back(value);else if(a==L"--output")o.output=value;else o.engine=value;}else if(a==L"--help"){AttachConsole(ATTACH_PARENT_PROCESS);logLine(L"DiskInventory --root PATH [--root PATH] --output FILE.html [--include-hidden] [--engine auto|directory|mft] [--gui]");LocalFree(argv);return 0;}else throw std::runtime_error("Unknown or incomplete argument: "+utf8(a));}
  LocalFree(argv);argv=nullptr;
  if(o.output.empty()) o.output=defaultOutput(gui);
  if(!gui){AttachConsole(ATTACH_PARENT_PROCESS);cleanOptions(o);auto inv=scan(o);saveReport(inv,o);logLine(L"Report: "+o.output+L"; files="+std::to_wstring(inv.files)+L"; directories="+std::to_wstring(inv.folders));return inv.cancelled?3:inv.errors?2:0;}
  CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
  SetProcessDPIAware();
  if(HDC screen = GetDC(nullptr)) {
   uiDpi = GetDeviceCaps(screen, LOGPIXELSX);
   ReleaseDC(nullptr, screen);
  }
  WNDCLASSW wc{};wc.lpfnWndProc=windowProc;wc.hInstance=instance;wc.lpszClassName=L"DiskInventoryWindow";wc.hCursor=LoadCursorW(nullptr,IDC_ARROW);wc.hbrBackground=(HBRUSH)(COLOR_WINDOW+1);RegisterClassW(&wc);
  RECT initial{0, 0, uiPixels(790), uiPixels(430)};
  AdjustWindowRectEx(&initial, windowStyle, FALSE, 0);
  HWND win=CreateWindowExW(0,wc.lpszClassName,L"磁盘文件清单 · 离线 HTML 扫描器",windowStyle,CW_USEDEFAULT,CW_USEDEFAULT,initial.right-initial.left,initial.bottom-initial.top,nullptr,nullptr,instance,nullptr);
  if(!win)throw std::runtime_error("Cannot create window");if(!o.roots.empty()){std::wstring roots;for(auto&r:o.roots){if(!roots.empty())roots+=L"\r\n";roots+=r;}SetWindowTextW(rootEdit,roots.c_str());}SetWindowTextW(outEdit,o.output.c_str());if(o.hidden)SendMessageW(hiddenCheck,BM_SETCHECK,BST_CHECKED,0);ShowWindow(win,show);MSG msg;while(GetMessageW(&msg,nullptr,0,0)>0){if(!IsDialogMessageW(win,&msg)){TranslateMessage(&msg);DispatchMessageW(&msg);}}CoUninitialize();return 0;
 }catch(const std::exception&e){if(argv)LocalFree(argv);AttachConsole(ATTACH_PARENT_PROCESS);logLine(L"Error: "+wide(e.what()));if(gui)MessageBoxW(nullptr,wide(e.what()).c_str(),L"错误",MB_OK|MB_ICONERROR);return 1;}
}
