#pragma once
#include <array>
#include <vector>
#include <utility>
#include <cstring>
#include <cstdlib>
#include <cstdio>
inline bool moe_direct() {
 const char *v=std::getenv("MOE_TRANSPORT");
 if(!v || !std::strcmp(v,"dram")) return false;
 if(!std::strcmp(v,"direct")) return true;
 std::fprintf(stderr,"MOE_TRANSPORT must be dram or direct\n");std::exit(2);
}
inline bool moe_domains() {
 const char *v=std::getenv("MOE_LOCALITY");
 if(!v || !std::strcmp(v,"global")) return false;
 if(!std::strcmp(v,"domains") && moe_direct()) return true;
 std::fprintf(stderr,"MOE_LOCALITY domains requires direct transport\n");std::exit(2);
}
inline std::pair<int,int> moe_cpu(int domain) {
 return moe_domains()?std::make_pair((domain/2)*2,(domain%2)*4):std::make_pair(5,5);
}
inline std::vector<std::pair<int,int>> moe_nodes() {
#ifdef AE_REPRO
 if(moe_domains()) {
  std::vector<std::pair<int,int>> nodes;
  for(int d=0;d<4;++d) {auto cpu=moe_cpu(d);
   for(auto xy:std::vector<std::pair<int,int>>{{0,1},{0,2},{0,3},{1,0},{1,1},{1,2}})
    nodes.emplace_back(cpu.first+xy.first,cpu.second+xy.second);
  }
  return nodes;
 }
 return AE_GPU_COORDS;
#else
 if(moe_domains()){std::fprintf(stderr,"MoE domains requires AE profile\n");std::exit(2);}
 return {{0,0},{0,1},{0,2},{2,0},{2,1},{2,2}};
#endif
}

inline int moe_microbatch() {
 const char *value=std::getenv("MOE_MICROBATCH");if(!value)return 0;
 char *end=nullptr;long n=std::strtol(value,&end,10);
 if(!*value || *end || n<0 || n>4096){std::fprintf(stderr,"MOE_MICROBATCH must be 0..4096\n");std::exit(2);}
 return int(n);
}
