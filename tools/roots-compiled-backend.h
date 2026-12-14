#pragma once
// Windows RQA1 inference adapter from Roots; no HTTP listener or server routes.
// qwentts.cpp retains exclusive ownership of OpenAI-compatible HTTP.
#include "tts-server.h"
#include <windows.h>
#include <shellapi.h>
#include <algorithm>
#include <filesystem>
#include <stdexcept>
#include <limits>
#include <cwchar>
#include <chrono>
#include <array>
#include <utility>
#include <cstdint>

namespace roots_compiled_backend {
struct handle{
    HANDLE h=nullptr;
    handle()=default;explicit handle(HANDLE x):h(x){}
    ~handle(){reset();}
    handle(const handle&)=delete;handle& operator=(const handle&)=delete;
    void reset(HANDLE x=nullptr){if(h&&h!=INVALID_HANDLE_VALUE)CloseHandle(h);h=x;}
};
void checked(bool ok,const char* what){
    if(!ok)throw std::runtime_error(std::string(what)+": "+std::to_string(GetLastError()));
}
std::wstring quote(const std::wstring& s){
    std::wstring out=L"\"";size_t slash=0;
    for(wchar_t c:s){
        if(c==L'\\'){++slash;continue;}
        out.append(c==L'"'?slash*2+1:slash,L'\\');slash=0;out+=c;
    }
    out.append(slash*2,L'\\');out+=L'"';return out;
}
std::string utf8(const std::wstring& s){
    if(s.empty())return {};
    int n=WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,s.data(),int(s.size()),nullptr,0,nullptr,nullptr);
    checked(n>0,"UTF-8 conversion");std::string out(n,'\0');
    checked(WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,s.data(),int(s.size()),out.data(),n,nullptr,nullptr)==n,"UTF-8 conversion");
    return out;
}
void transfer(HANDLE h,void* data,size_t n,bool write){
    auto* p=static_cast<unsigned char*>(data);
    while(n){DWORD done=0,limit=DWORD(std::min<size_t>(n,1u<<20));
        BOOL ok=write?WriteFile(h,p,limit,&done,nullptr):ReadFile(h,p,limit,&done,nullptr);
        checked(ok&&done,write?"audio pipe write":"audio pipe read");p+=done;n-=done;
    }
}
// Private anonymous mapping, inherited only by the selected controller.
struct mapped_view {
    const float* data=nullptr;
    ~mapped_view(){if(data)UnmapViewOfFile(data);}
    mapped_view()=default;
    mapped_view(const mapped_view&)=delete;
    mapped_view& operator=(const mapped_view&)=delete;
};
class channel{
    static constexpr size_t pcm_capacity=32*1920;
    handle job_,process_,input_,output_;
    mapped_view pcm_view_;
    bool shared_pcm_=false;
    std::mutex mutex_;
    std::atomic<bool> healthy_{false};
    void write(const void* p,size_t n){transfer(input_.h,const_cast<void*>(p),n,true);}
    void read(void* p,size_t n){transfer(output_.h,p,n,false);}
public:
    explicit channel(const std::vector<std::wstring>& args,bool shared_pcm=false):shared_pcm_(shared_pcm){
        SECURITY_ATTRIBUTES sa{sizeof(sa),nullptr,TRUE};
        HANDLE a=nullptr,b=nullptr;handle child_in,child_out,child_err,thread;
        checked(CreatePipe(&a,&b,&sa,0),"stdin pipe");child_in.reset(a);input_.reset(b);
        checked(SetHandleInformation(input_.h,HANDLE_FLAG_INHERIT,0),"stdin inheritance");
        checked(CreatePipe(&a,&b,&sa,0),"stdout pipe");output_.reset(a);child_out.reset(b);
        checked(SetHandleInformation(output_.h,HANDLE_FLAG_INHERIT,0),"stdout inheritance");
        HANDLE err=GetStdHandle(STD_ERROR_HANDLE);
        checked(DuplicateHandle(GetCurrentProcess(),err,GetCurrentProcess(),&a,0,TRUE,DUPLICATE_SAME_ACCESS),"stderr inheritance");
        child_err.reset(a);
        job_.reset(CreateJobObjectW(nullptr,nullptr));checked(job_.h!=nullptr,"audio process job");
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};limits.BasicLimitInformation.LimitFlags=JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        checked(SetInformationJobObject(job_.h,JobObjectExtendedLimitInformation,&limits,sizeof(limits)),"audio process job limits");
        STARTUPINFOEXW si{};si.StartupInfo.cb=sizeof(si);
        si.StartupInfo.dwFlags=STARTF_USESTDHANDLES;si.StartupInfo.hStdInput=child_in.h;si.StartupInfo.hStdOutput=child_out.h;si.StartupInfo.hStdError=child_err.h;
        SIZE_T attr_size=0;InitializeProcThreadAttributeList(nullptr,1,0,&attr_size);
        std::vector<unsigned char> attr(attr_size);si.lpAttributeList=reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attr.data());
        checked(InitializeProcThreadAttributeList(si.lpAttributeList,1,0,&attr_size),"audio process attribute list");
        struct attr_guard{LPPROC_THREAD_ATTRIBUTE_LIST p;~attr_guard(){DeleteProcThreadAttributeList(p);}} guard{si.lpAttributeList};
        std::vector<HANDLE> allowed{child_in.h,child_out.h,child_err.h};
        handle mapping;
        auto child_args=args;
        if(shared_pcm_){
            mapping.reset(CreateFileMappingW(INVALID_HANDLE_VALUE,&sa,PAGE_READWRITE,0,
                                           DWORD(pcm_capacity*sizeof(float)),nullptr));
            checked(mapping.h!=nullptr,"private PCM mapping");
            pcm_view_.data=static_cast<const float*>(MapViewOfFile(mapping.h,FILE_MAP_READ,0,0,pcm_capacity*sizeof(float)));
            checked(pcm_view_.data!=nullptr,"private PCM view");
            allowed.push_back(mapping.h);
            child_args.push_back(L"--pcm-map-handle");
            child_args.push_back(std::to_wstring(reinterpret_cast<uintptr_t>(mapping.h)));
        }
        checked(UpdateProcThreadAttribute(si.lpAttributeList,0,PROC_THREAD_ATTRIBUTE_HANDLE_LIST,allowed.data(),allowed.size()*sizeof(HANDLE),nullptr,nullptr),"audio process inherited handles");
        std::wstring cmd;
        for(auto& arg:child_args){if(!cmd.empty())cmd+=L' ';cmd+=quote(arg);}
        PROCESS_INFORMATION pi{};
        checked(CreateProcessW(nullptr,cmd.data(),nullptr,nullptr,TRUE,EXTENDED_STARTUPINFO_PRESENT|CREATE_SUSPENDED,
                               nullptr,nullptr,&si.StartupInfo,&pi),"start resident Roots controller");
        process_.reset(pi.hProcess);thread.reset(pi.hThread);
        if(!AssignProcessToJobObject(job_.h,process_.h)){auto error=GetLastError();TerminateProcess(process_.h,1);SetLastError(error);checked(false,"assign audio process job");}
        checked(ResumeThread(thread.h)!=DWORD(-1),"resume resident Roots controller");
        child_in.reset();child_out.reset();child_err.reset();
        const auto start=std::chrono::steady_clock::now();
        // Startup timeout includes first-run cache preparation.
        for(;;){
            DWORD available=0;checked(PeekNamedPipe(output_.h,nullptr,0,nullptr,&available,nullptr),"controller readiness pipe");
            if(available>=4)break;
            if(WaitForSingleObject(process_.h,0)==WAIT_OBJECT_0)throw std::runtime_error("controller exited before readiness");
            if(std::chrono::steady_clock::now()-start>std::chrono::minutes(10))throw std::runtime_error("controller startup timeout");
            Sleep(20);
        }
        char magic[4];read(magic,4);
        if(std::memcmp(magic,shared_pcm_?"RQA2":"RQA1",4)!=0)throw std::runtime_error("invalid Roots audio channel magic");
        healthy_=true;
    }
    ~channel(){
        if(healthy_){try{write("Q",1);}catch(...){}}
        input_.reset();
        if(process_.h)WaitForSingleObject(process_.h,3000);
        job_.reset();
    }
    bool healthy()const{return healthy_.load() && WaitForSingleObject(process_.h,0)==WAIT_TIMEOUT;}
    int synthesize(const tts_request& req,const tts_sink& sink,std::string& err){
        const auto arrived=std::chrono::steady_clock::now();
        std::lock_guard<std::mutex> lock(mutex_);
        const auto started=std::chrono::steady_clock::now();
        auto elapsed=[](auto begin){return std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-begin).count();};
        if(!healthy_){err="resident audio engine unavailable";return -3;}
        // Unsupported sampling/voice controls are rejected, not ignored.
        if(req.input.empty()||req.input.size()>4096||req.input.find('\0')!=std::string::npos||
           req.lang.size()>64||req.lang.find('\0')!=std::string::npos||
           (!req.voice.empty()&&req.voice!="elusiaa")||!req.instructions.empty()||req.speed!=1.f||
           req.max_new_tokens!=-1||req.top_k!=-1||req.subtalker_top_k!=-1||
           !std::isnan(req.temperature)||!std::isnan(req.top_p)||!std::isnan(req.repetition_penalty)||
           !std::isnan(req.subtalker_temperature)||!std::isnan(req.subtalker_top_p)||
           req.seed < -1 || req.seed > std::numeric_limits<uint32_t>::max()){
            err="unsupported voice, instructions, speed, sampling controls, or request bounds";return -1;
        }
        try{
            write("S",1);uint32_t fields[]={uint32_t(req.input.size()),uint32_t(req.lang.size()),req.seed<0?42u:uint32_t(req.seed)};
            write(fields,sizeof(fields));unsigned char streaming=req.format=="pcm";write(&streaming,1);
            write(req.input.data(),req.input.size());if(!req.lang.empty())write(req.lang.data(),req.lang.size());
            bool cancelled=false;size_t total=0,chunks=0;double first_pcm=0.;
            for(;;){
                char kind=0;read(&kind,1);
                if(kind=='D'){
                    if(!total)throw std::runtime_error("empty audio reply");
                    std::fprintf(stderr,"roots_audio_host_request=yes format=%s samples=%zu chunks=%zu queue_ms=%.3f first_pcm_ms=%.3f elapsed_ms=%.3f cancelled=%s pcm_transport=%s shared_pcm_bytes=%zu\n",
                        req.format.c_str(),total,chunks,std::chrono::duration<double,std::milli>(started-arrived).count(),first_pcm,elapsed(started),cancelled?"yes":"no",
                        shared_pcm_?"shared":"pipe",shared_pcm_?total*sizeof(float):0);
                    return cancelled?-3:0;
                }
                if(kind=='I'&&!total){err="invalid input, language, or context length";return -1;}
                if(kind=='E')throw std::runtime_error("resident inference failed");
                if(kind!=(shared_pcm_?'M':'P'))throw std::runtime_error("invalid audio reply");
                uint32_t n=0;read(&n,4);
                if(!n||n>pcm_capacity||total+n>pcm_capacity)throw std::runtime_error("audio reply bounds");
                std::vector<float> pcm;
                const float* samples=nullptr;
                if(shared_pcm_){
                    // RQA2 publishes monotonically increasing, immutable
                    // ranges. Controller cannot reuse them until the next
                    // request; the sink consumes synchronously before that.
                    MemoryBarrier();
                    samples=pcm_view_.data+total;
                }else{
                    pcm.resize(n);read(pcm.data(),size_t(n)*4);samples=pcm.data();
                }
                total+=n;
                for(size_t i=0;i<n;++i)if(!std::isfinite(samples[i]))throw std::runtime_error("nonfinite PCM");
                // If the client disconnects, drain the bounded current
                // utterance before accepting another; never desynchronize.
                if(!chunks)first_pcm=elapsed(started);
                ++chunks;
                if(!cancelled&&!sink(samples,int(n)))cancelled=true;
            }
        }catch(const std::exception&){healthy_=false;err="resident Roots audio channel failed; restart required";return -3;}
    }
};

inline int run() {
    try {
        int argc=0;
        wchar_t** argv=CommandLineToArgvW(GetCommandLineW(),&argc);
        if(!argv)throw std::runtime_error("cannot read Windows arguments");
        struct arg_guard { wchar_t** p; ~arg_guard(){LocalFree(p);} } guard{argv};
        std::wstring python=L"python",controller;
        std::string alias="roots-qwen";
        server_config cfg;cfg.local_private_backend=true;cfg.port=8086;
        std::vector<std::wstring> worker;
        bool tail=false,shared_pcm=false;
        for(int i=3;i<argc;++i){
            std::wstring arg=argv[i];
            if(tail){worker.push_back(arg);continue;}
            if(arg==L"--"){tail=true;continue;}
            if(arg==L"--roots-shared-pcm"){shared_pcm=true;continue;}
            if(arg==L"--help"||arg==L"-h"){
                std::puts("tts-server --backend roots --roots-python PYTHON --roots-controller SCRIPT [--alias NAME] [--port PORT] [--roots-shared-pcm] -- [Roots controller arguments]");
                return 0;
            }
            if(arg!=L"--roots-python"&&arg!=L"--roots-controller"&&arg!=L"--alias"&&arg!=L"--host"&&arg!=L"--port")
                throw std::invalid_argument("unknown Roots host option; pass inference options after --");
            if(++i>=argc)throw std::invalid_argument("missing Roots host option value");
            std::wstring value=argv[i];
            if(arg==L"--roots-python")python=value;
            else if(arg==L"--roots-controller")controller=value;
            else if(arg==L"--alias")alias=utf8(value);
            else if(arg==L"--host")cfg.host=utf8(value);
            else{size_t used=0;cfg.port=std::stoi(value,&used);if(used!=value.size())throw std::invalid_argument("invalid port");}
        }
        if(controller.empty()||python.empty()||alias.empty()||alias.size()>128||
           cfg.host!="127.0.0.1"||cfg.port<1||cfg.port>65535)
            throw std::invalid_argument("Roots mode requires a controller, valid alias/port and loopback host");
        for(const auto& arg:worker){
            if(arg==L"--serve"||arg==L"--interactive"||arg==L"--stream-test"||arg==L"--native-channel"||arg==L"--pcm-map-handle"||arg.rfind(L"--pcm-map-handle=",0)==0||arg==L"--host"||arg==L"--port")
                throw std::invalid_argument("Roots controller must use its private binary channel only");
        }
        std::vector<std::wstring> command{python,L"-u",std::filesystem::absolute(controller).wstring(),L"--native-channel"};
        command.insert(command.end(),worker.begin(),worker.end());
        channel engine(command,shared_pcm);
        tts_backend be;be.model_id=alias;be.voices={"elusiaa"};
        be.healthy=[&]{return engine.healthy();};
        be.synthesize=[&](const tts_request& req,const tts_sink& sink,std::string& err){return engine.synthesize(req,sink,err);};
        std::fprintf(stderr,"roots_compiled_backend_ready=yes http_core=qwentts.cpp controller=%s\n",shared_pcm?"RQA2":"RQA1");
        return tts_server_run(be,cfg);
    } catch(const std::exception& e) {
        std::fprintf(stderr,"Roots backend: %s\n",e.what());return 1;
    }
}
} // namespace roots_compiled_backend
