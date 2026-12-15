#include "diagnostic.hpp"
#include "km3/clock.hpp"
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/syscall.h>
#include <unistd.h>
namespace s06diag {
thread_local HealthRead health;
struct Entry { const char* kind; std::uint64_t at,tid,id; std::array<std::uint64_t,12> values; };
constexpr unsigned capacity=131072;
Entry entries[capacity]{};
std::atomic<unsigned> count{0};
void Record(const char* kind,std::uint64_t id,std::array<std::uint64_t,12> v) noexcept {
 const auto at=km3::MonotonicUs();const auto n=count.fetch_add(1,std::memory_order_relaxed);
 if(n<capacity) entries[n]={kind,at,static_cast<std::uint64_t>(::syscall(SYS_gettid)),id,v};
}
void Dump() noexcept {
 const auto* path=std::getenv("S06_DIAGNOSTIC_PATH"); if(!path)return;
 FILE* f=std::fopen(path,"w");if(!f)return;
 std::fprintf(f,"ordinal\tat\ttid\tkind\tid\tv0\tv1\tv2\tv3\tv4\tv5\tv6\tv7\tv8\tv9\tv10\tv11\n");
 const auto n=count.load();for(unsigned i=0;i<n&&i<capacity;++i){const auto& x=entries[i];
 std::fprintf(f,"%u\t%llu\t%llu\t%s\t%llu",i,(unsigned long long)x.at,(unsigned long long)x.tid,x.kind,(unsigned long long)x.id);
 for(const auto v:x.values)std::fprintf(f,"\t%llu",(unsigned long long)v);std::fputc('\n',f);}
 std::fprintf(f,"# records=%u capacity=%u overflow=%u\n",n,capacity,n>capacity?n-capacity:0);std::fclose(f);
}
}
extern "C" char* __real_mkdtemp(char*);
extern "C" char* __wrap_mkdtemp(char*) {
 static thread_local char path[256];const auto* base=std::getenv("S06_DIAGNOSTIC_SCRATCH");
 if(!base)return nullptr;std::snprintf(path,sizeof(path),"%s/tXXXXXX",base);return __real_mkdtemp(path);
}
