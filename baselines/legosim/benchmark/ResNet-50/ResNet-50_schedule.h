#pragma once
#include <cstdlib>
#include <cstdio>
#include <algorithm>
inline int resnet_packet_images() {
  const char *value=std::getenv("RESNET_PACKET_IMAGES");
  if (!value) return 1;
  char *end=nullptr;long count=std::strtol(value,&end,10);
  if (!*value || *end || count<1 || count>16) {
    std::fprintf(stderr,"RESNET_PACKET_IMAGES must be 1..16\n");std::exit(2);
  }
  return static_cast<int>(count);
}

#include <cstring>
inline bool resnet_domains() {
 const char *v=std::getenv("RESNET_LAYOUT");
 if(!v || !std::strcmp(v,"shared"))return false;
 if(!std::strcmp(v,"domains"))return true;
 std::fprintf(stderr,"RESNET_LAYOUT must be shared or domains\n");std::exit(2);
}
inline bool resnet_direct() {
 const char *v=std::getenv("RESNET_ROUTE");
 if(!v || !std::strcmp(v,"relay"))return false;
 if(!std::strcmp(v,"direct"))return true;
 std::fprintf(stderr,"RESNET_ROUTE must be relay or direct\n");std::exit(2);
}
