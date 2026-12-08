#pragma once
#include <cstdio>
#include <cstdlib>
#include <cstddef>
#include <string>
inline void ae_dump(const char *label,const void *data,size_t size) {
    std::string name=std::string("ae_")+label+".bin";
    FILE *file=std::fopen(name.c_str(),"wb");
    if (!file || std::fwrite(data,1,size,file)!=size) { std::perror("AE dump"); std::exit(2); }
    std::fclose(file);
}
inline void ae_info(const char *name,int size,int steps) {
    FILE *file=std::fopen("ae_info.txt","w");
    if (!file) std::exit(2);
    std::fprintf(file,"%s %d %d\n",name,size,steps); std::fclose(file);
}
#include <cstdint>
inline uint64_t ae_hash(const void *data, size_t size) {
    const unsigned char *p = static_cast<const unsigned char *>(data);
    uint64_t h = 14695981039346656037ULL;
    while (size--) { h ^= *p++; h *= 1099511628211ULL; }
    return h;
}
inline void ae_fingerprint(const char *label, const void *data, size_t size) {
    std::printf("AE_%s bytes=%zu fnv1a=%016llx\n", label, size,
                static_cast<unsigned long long>(ae_hash(data, size)));
}
