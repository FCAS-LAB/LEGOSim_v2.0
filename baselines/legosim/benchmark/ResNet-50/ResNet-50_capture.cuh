#pragma once
#ifdef AE_REPRO
#include <cstdint>
#include <fstream>
#include <string>
#include <vector>
#include <stdexcept>
inline std::vector<float> ae_copy_tensor(const float *device,std::size_t size) {
    std::vector<float> host(size);
    if(cudaMemcpy(host.data(),device,size*sizeof(float),cudaMemcpyDeviceToHost)!=cudaSuccess)
        throw std::runtime_error("Cannot capture ResNet tensor");
    return host;
}
inline void ae_tensor_write(std::ofstream &file,const std::vector<float> &data) {
    file.write(reinterpret_cast<const char *>(data.data()),data.size()*sizeof(float));
}
inline void ae_record_conv(const float *input,const float *kernel,const float *output,
                           int width,int height,int in_channels,int out_width,int out_height,
                           int out_channels,int kernel_size,int stride,int padding) {
    static unsigned index=0;
    int32_t shape[]={width,height,in_channels,out_width,out_height,out_channels,kernel_size,stride,padding};
    std::ofstream file("ae_CONV_"+std::to_string(index++)+".bin",std::ios::binary);
    file.write(reinterpret_cast<const char *>(shape),sizeof(shape));
    ae_tensor_write(file,ae_copy_tensor(input,width*height*in_channels));
    ae_tensor_write(file,ae_copy_tensor(kernel,kernel_size*kernel_size*in_channels*out_channels));
    ae_tensor_write(file,ae_copy_tensor(output,out_width*out_height*out_channels));
}
inline void ae_record_add(const float *a,const float *b,const float *output,int size) {
    static unsigned index=0;int32_t count=size;
    std::ofstream file("ae_ADD_"+std::to_string(index++)+".bin",std::ios::binary);
    file.write(reinterpret_cast<const char *>(&count),sizeof(count));
    ae_tensor_write(file,ae_copy_tensor(a,size));ae_tensor_write(file,ae_copy_tensor(b,size));
    ae_tensor_write(file,ae_copy_tensor(output,size));
}
#endif
