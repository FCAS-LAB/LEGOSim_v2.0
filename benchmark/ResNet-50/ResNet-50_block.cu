#include "ResNet-50_schedule.h"
#include<stdio.h>
#include<iostream>
#include<cuda_runtime.h>
#include<stdlib.h>
#include<device_launch_parameters.h>
#include<random>
#include <curand.h>
#include <curand_kernel.h>
#include <ctime>
#include <sys/time.h>
#include "apis_cu.h"
#include <thrust/extrema.h>
#include "ResNet-50.cuh"
#include "ResNet-50_capture.cuh"

#define THREADSIZE 4

using namespace std;


void conv_block(float* M1, float* M1_out, float* kernel, int width, int height, int in_channels, int out_width, int out_height, int out_channels = 56, int padding = 3, int stride = 2, int kernel_size = 1) {
	//float* M1, * M1_out;

	// cudaMalloc((void**)&M1, sizeof(float) * width * height * in_channels);
	// cudaMalloc((void**)&M1_out, sizeof(float) * out_width * out_height * out_channels);
	dim3 threadPerblock(THREADSIZE, THREADSIZE, THREADSIZE);
	dim3 blockPerGrid((out_width + threadPerblock.x - 1) / threadPerblock.x,
		(out_height + threadPerblock.y - 1) / threadPerblock.y,
		(out_channels + threadPerblock.z - 1) / threadPerblock.z);
	// 使用第一个卷积层进行特征提取
	conv <<<blockPerGrid, threadPerblock>>> (M1, kernel, M1_out, width, height, in_channels, out_channels, kernel_size, stride, padding);
	cudaDeviceSynchronize();

	float* mean_value, * stddev;
	cudaMalloc((void**)&mean_value, sizeof(float) * out_channels);
	cudaMalloc((void**)&stddev, sizeof(float) * out_channels);

	dim3 threadPerblock_2(out_channels);
	dim3 blockPerGrid_2(1);
	compute_mean_stddev <<<blockPerGrid_2, threadPerblock_2>>> (M1_out, mean_value, stddev, out_width, out_height, out_channels);

	cudaDeviceSynchronize();
	dim3 blockPerGrid3((out_width + threadPerblock.x - 1) / threadPerblock.x,
		(out_height + threadPerblock.y - 1) / threadPerblock.y,
		(out_channels + threadPerblock.z - 1) / threadPerblock.z);
	// 将结果经过批量归一化和ReLU激活函数
	BatchNormed <<<blockPerGrid3, threadPerblock>>> (out_channels, out_width, out_height, M1_out, mean_value, stddev);
	cudaDeviceSynchronize();

	ReLu <<<blockPerGrid3, threadPerblock>>> (out_channels, out_width, out_height, M1_out);
	cudaDeviceSynchronize();
#ifdef AE_REPRO
    ae_record_conv(M1,kernel,M1_out,width,height,in_channels,out_width,out_height,out_channels,kernel_size,stride,padding);
#endif
	cudaFree(mean_value);
	cudaFree(stddev);
}

//残差块
void bnk1(float* M1, float* M_out, int width, int height, int in_channels, int out_channels,int padding, int stride = 2) {
	float* kernel;
	int kernel_size_first = 1;
	int out_channels_first = out_channels/4;
	cudaMalloc((void**)&kernel, sizeof(float) * in_channels * kernel_size_first * kernel_size_first * out_channels_first);
	int out_width = (width - kernel_size_first + 2 * padding) / stride + 1;
	int out_height = (width - kernel_size_first + 2 * padding) / stride + 1;
	
	float* M1_out;
	cudaMalloc((void**)&M1_out, sizeof(float) * out_width * out_height * out_channels_first);
	dim3 threadPerblock(THREADSIZE, THREADSIZE, THREADSIZE);
	dim3 blockPerGrid((kernel_size_first + threadPerblock.x - 1) / threadPerblock.x,
		(kernel_size_first + threadPerblock.y - 1) / threadPerblock.y,
		(in_channels + threadPerblock.z - 1) / threadPerblock.z);
	Initialize <<<blockPerGrid, threadPerblock>>> (kernel, kernel_size_first, kernel_size_first, in_channels,out_channels_first);
	cudaDeviceSynchronize();
	conv_block(M1, M1_out, kernel, width, height, in_channels, out_width, out_height, out_channels_first, padding, stride, kernel_size_first);
	cudaFree(kernel);
	//
	cout<<"###############################################################################################"<<endl;
	cout<<"##################################### check point first ########################################"<<endl;
	cout<<"###############################################################################################"<<endl;
	int kernel_size_res = 1;
	int out_channels_res = out_channels;
	cudaMalloc((void**)&kernel, sizeof(float) * in_channels * kernel_size_res * kernel_size_res * out_channels_res);
	out_width = (width - kernel_size_res + 2 * padding) / stride + 1;
	out_height = (width - kernel_size_res + 2 * padding) / stride + 1;
	
	float* Mres_out;
	cudaMalloc((void**)&Mres_out, sizeof(float) * out_width * out_height * out_channels_res);
	dim3 blockPerGrid_res((kernel_size_res + threadPerblock.x - 1) / threadPerblock.x,
		(kernel_size_res + threadPerblock.y - 1) / threadPerblock.y,
		(in_channels + threadPerblock.z - 1) / threadPerblock.z);
	
	Initialize <<<blockPerGrid_res, threadPerblock>>> (kernel, kernel_size_res, kernel_size_res, in_channels,out_channels_res);
	cudaDeviceSynchronize();
	conv_block(M1, Mres_out, kernel, width, height, in_channels, out_width, out_height, out_channels_res, padding, stride, kernel_size_res);
	cudaFree(kernel);
	//
	cout<<"###############################################################################################"<<endl;
	cout<<"##################################### check point two ########################################"<<endl;
	cout<<"###############################################################################################"<<endl;
	width = out_width; height = out_height; in_channels = out_channels_first;
	int out_channels_sec = out_channels/4;
	int kernel_size_sec = 3;
	padding = width/2+1;
	cudaMalloc((void**)&kernel, sizeof(float) * in_channels * kernel_size_sec * kernel_size_sec * out_channels_sec);
	out_width = (width - kernel_size_sec + 2 * padding) / stride + 1;
	out_height = (width - kernel_size_sec + 2 * padding) / stride + 1;
	float* M2_out;
	cudaMalloc((void**)&M2_out, sizeof(float) * out_width * out_height * out_channels_sec);
	dim3 blockPerGrid2((kernel_size_sec + threadPerblock.x - 1) / threadPerblock.x,
		(kernel_size_sec + threadPerblock.y - 1) / threadPerblock.y,
		(in_channels + threadPerblock.z - 1) / threadPerblock.z);
	Initialize <<<blockPerGrid2, threadPerblock>>> (kernel, kernel_size_sec, kernel_size_sec, in_channels,out_channels_sec);
	cudaDeviceSynchronize();
	conv_block(M1_out, M2_out, kernel, width, height, in_channels, out_width, out_height, out_channels_sec, padding, stride, kernel_size_sec);
	cudaFree(kernel);
	//
	cout<<"###############################################################################################"<<endl;
	cout<<"##################################### check point three ########################################"<<endl;
	cout<<"###############################################################################################"<<endl;
	width = out_width; height = out_height; in_channels = out_channels_sec;
	int out_channels_third = out_channels;
	int kernel_size_third = 1;
	padding = width/2;
	cudaMalloc((void**)&kernel, sizeof(float) * in_channels * kernel_size_third * kernel_size_third * out_channels_third);
	out_width = (width - kernel_size_third + 2 * padding) / stride + 1;
	out_height = (width - kernel_size_third + 2 * padding) / stride + 1;
	float* M3_out;
	cudaMalloc((void**)&M3_out, sizeof(float) * out_width * out_height * out_channels_third);
	dim3 blockPerGrid3((kernel_size_third + threadPerblock.x - 1) / threadPerblock.x,
		(kernel_size_third + threadPerblock.y - 1) / threadPerblock.y,
		(in_channels + threadPerblock.z - 1) / threadPerblock.z);
	Initialize <<<blockPerGrid3, threadPerblock>>> (kernel, kernel_size_third, kernel_size_third, in_channels,out_channels_third);
	cudaDeviceSynchronize();
	conv_block(M2_out, M3_out, kernel, width, height, in_channels, out_width, out_height, out_channels_third, padding, stride, kernel_size_third);
	cudaFree(kernel);
	cout<<"###############################################################################################"<<endl;
	cout<<"##################################### check point four ########################################"<<endl;
	cout<<"###############################################################################################"<<endl;
	width = out_width; height = out_height; in_channels = out_channels_third;
	dim3 blockPerGrid4((width + threadPerblock.x - 1) / threadPerblock.x,
		(height + threadPerblock.y - 1) / threadPerblock.y,
		(out_channels_third + threadPerblock.z - 1) / threadPerblock.z);
	add<<<blockPerGrid4, threadPerblock>>>(M3_out,Mres_out,M_out,width,height,in_channels);
#ifdef AE_REPRO
    ae_record_add(M3_out,Mres_out,M_out,width*height*in_channels);
#endif
	cudaFree(M1_out);
	cudaFree(Mres_out);
	cudaFree(M2_out);
	cudaFree(M3_out);
}

void bnk2(float* M1, float* M_out, int width, int height, int in_channels, int stride = 2) {
	cout<<"###############################################################################################"<<endl;
	cout<<"##################################### check point five ########################################"<<endl;
	cout<<"###############################################################################################"<<endl;
	int padding=width/2;
	float* kernel;
	int kernel_size_first = 1;
	int out_channels_first = in_channels/4;
	cudaMalloc((void**)&kernel, sizeof(float) * in_channels * kernel_size_first * kernel_size_first * out_channels_first);
	int out_width = (width - kernel_size_first + 2 * padding) / stride + 1;
	int out_height = (width - kernel_size_first + 2 * padding) / stride + 1;
	
	float* M1_out;
	cudaMalloc((void**)&M1_out, sizeof(float) * out_width * out_height * out_channels_first);
	dim3 threadPerblock(THREADSIZE, THREADSIZE, THREADSIZE);
	dim3 blockPerGrid((kernel_size_first + threadPerblock.x - 1) / threadPerblock.x,
		(kernel_size_first + threadPerblock.y - 1) / threadPerblock.y,
		(in_channels + threadPerblock.z - 1) / threadPerblock.z);
	Initialize <<<blockPerGrid, threadPerblock>>> (kernel, kernel_size_first, kernel_size_first, in_channels,out_channels_first);
	cudaDeviceSynchronize();
	conv_block(M1, M1_out, kernel, width, height, in_channels, out_width, out_height, out_channels_first, padding, stride, kernel_size_first);

	//
	cout<<"###############################################################################################"<<endl;
	cout<<"##################################### check point six ########################################"<<endl;
	cout<<"###############################################################################################"<<endl;
	int kernel_size_res = 1;
	int out_channels_res = in_channels;

	out_width = (width - kernel_size_res + 2 * padding) / stride + 1;
	out_height = (width - kernel_size_res + 2 * padding) / stride + 1;
	
	float* Mres_out;
	cudaMalloc((void**)&Mres_out, sizeof(float) * out_width * out_height * out_channels_res);
	dim3 blockPerGrid_res((kernel_size_res + threadPerblock.x - 1) / threadPerblock.x,
		(kernel_size_res + threadPerblock.y - 1) / threadPerblock.y,
		(in_channels + threadPerblock.z - 1) / threadPerblock.z);
	Initialize <<<blockPerGrid_res, threadPerblock>>> (kernel, kernel_size_res, kernel_size_res, in_channels,out_channels_res);
	cudaDeviceSynchronize();
	ReLu <<<blockPerGrid_res, threadPerblock>>> (in_channels, width, height, M1);
	cudaDeviceSynchronize();
	cudaFree(kernel);
	//
	cout<<"###############################################################################################"<<endl;
	cout<<"##################################### check point seven ########################################"<<endl;
	cout<<"###############################################################################################"<<endl;
	width = out_width; height = out_height; in_channels = out_channels_first;
	int out_channels_sec = in_channels;
	int kernel_size_sec = 3;
	padding = padding+1;
	cudaMalloc((void**)&kernel, sizeof(float) * in_channels * kernel_size_sec * kernel_size_sec * out_channels_sec);
	out_width = (width - kernel_size_sec + 2 * padding) / stride + 1;
	out_height = (width - kernel_size_sec + 2 * padding) / stride + 1;
	float* M2_out;
	cudaMalloc((void**)&M2_out, sizeof(float) * out_width * out_height * out_channels_sec);
	dim3 blockPerGrid2((kernel_size_sec + threadPerblock.x - 1) / threadPerblock.x,
		(kernel_size_sec + threadPerblock.y - 1) / threadPerblock.y,
		(in_channels + threadPerblock.z - 1) / threadPerblock.z);
	Initialize <<<blockPerGrid2, threadPerblock>>> (kernel, kernel_size_sec, kernel_size_sec, in_channels,out_channels_sec);
	cudaDeviceSynchronize();
	conv_block(M1_out, M2_out, kernel, width, height, in_channels, out_width, out_height, out_channels_sec, padding, stride, kernel_size_sec);
	cudaFree(kernel);
	//
	cout<<"###############################################################################################"<<endl;
	cout<<"##################################### check point eight ########################################"<<endl;
	cout<<"###############################################################################################"<<endl;
	width = out_width; height = out_height; in_channels = out_channels_sec;
	int out_channels_third = in_channels*4;
	int kernel_size_third = 1;
	padding -= 1;
	cudaMalloc((void**)&kernel, sizeof(float) * in_channels * kernel_size_third * kernel_size_third * out_channels_third);
	out_width = (width - kernel_size_third + 2 * padding) / stride + 1;
	out_height = (width - kernel_size_third + 2 * padding) / stride + 1;
	float* M3_out;
	cudaMalloc((void**)&M3_out, sizeof(float) * out_width * out_height * out_channels_third);
	dim3 blockPerGrid3((kernel_size_third + threadPerblock.x - 1) / threadPerblock.x,
		(kernel_size_third + threadPerblock.y - 1) / threadPerblock.y,
		(in_channels + threadPerblock.z - 1) / threadPerblock.z);
	Initialize <<<blockPerGrid3, threadPerblock>>> (kernel, kernel_size_third, kernel_size_third, in_channels,out_channels_third);
	cudaDeviceSynchronize();
	conv_block(M2_out, M3_out, kernel, width, height, in_channels, out_width, out_height, out_channels_third, padding, stride, kernel_size_third);
	cudaFree(kernel);

	cout<<"###############################################################################################"<<endl;
	cout<<"##################################### check point nine ########################################"<<endl;
	cout<<"###############################################################################################"<<endl;
	width = out_width; height = out_height; in_channels = out_channels_third;
	dim3 blockPerGrid4((width + threadPerblock.x - 1) / threadPerblock.x,
		(height + threadPerblock.y - 1) / threadPerblock.y,
		(out_channels_third + threadPerblock.z - 1) / threadPerblock.z);
	add<<<blockPerGrid4, threadPerblock>>>(M3_out,M1,M_out,width,height,in_channels);
	cout<<"###############################################################################################"<<endl;
	cout<<"##################################### check point ten ########################################"<<endl;
	cout<<"###############################################################################################"<<endl;
	cudaFree(M1_out);
	cudaFree(Mres_out);
	cudaFree(M2_out);
	cudaFree(M3_out);
}

int main(int argc, char** argv) {
    int idX = atoi(argv[1]); // 假设是 0
    int idY = atoi(argv[2]); // 层级 1, 2, 3, 4
    int batch = atoi(argv[3]);

    // 【修改点 1】确定流水线上下游节点的坐标
    // 假设 CPU 在 (idX, 0)
    int src_node_x = idY==1 ? (resnet_domains()?idX:(resnet_direct()?1:5)) : idX;
    int src_node_y = idY==1 ? (resnet_direct()?0:5) : idY-1;

    int dst_node_x = idY==4 && !resnet_domains()?5:idX;
    int dst_node_y = (idY == 4) ? 5 : (idY + 1);

    int width = 0, height = 0, channels = 0;
    int out_width = 0, out_height = 0, out_channels = 0;

#ifdef AE_REPRO
    const int feature = 16;
#else
    const int feature = 2;
#endif
    if (idY<1 || idY>4) return 1;
    width = height = idY==1 ? feature : (feature+(1<<(idY-2))-1)/(1<<(idY-2));
    out_width = out_height = idY==1 ? feature : (width+1)/2;
    channels = idY==1 ? 1 : (1<<idY);
    out_channels = 1<<(idY+1);


    float *M, *M_out;
    const int packet=resnet_packet_images();
    const int input_values=width*height*channels,output_values=out_width*out_height*out_channels;
    int64_t *M_int, *M_out_int,*input_packet,*output_packet;
    cudaMalloc((void **)&input_packet, sizeof(int64_t)*packet*input_values);
    cudaMalloc((void **)&M, sizeof(float) * width * height * channels);
    cudaMalloc((void **)&M_out, sizeof(float) * out_width * out_height * out_channels);
    cudaMalloc((void **)&output_packet, sizeof(int64_t)*packet*output_values);

    // 【修改点 3】以流水线的方式迭代处理 Batch
    for (int start=0;start<batch;start+=packet)
    {
        const int count=std::min(packet,batch-start);
        // 从上游（CPU 或上一层 GPU）接收数据
        receiveMessage(idX, idY, src_node_x, src_node_y, input_packet, count*input_values*sizeof(int64_t));
        for(int j=0;j<count;++j) {
        const int i=start+j;
        M_int=input_packet+j*input_values;
        M_out_int=output_packet+j*output_values;
        
        dim3 threadPerBlock(THREADSIZE, THREADSIZE, THREADSIZE);
        dim3 blockPerGrid((width + threadPerBlock.x - 1) / threadPerBlock.x,
                          (height + threadPerBlock.y - 1) / threadPerBlock.y,
                          (channels + threadPerBlock.z - 1) / threadPerBlock.z);

        intTofloat<<<blockPerGrid, threadPerBlock>>>(M_int, M, width, height, channels);
#ifdef AE_REPRO
        if(i==0) {
            auto raw=std::vector<int64_t>(width*height*channels);
            cudaMemcpy(raw.data(),M_int,raw.size()*sizeof(int64_t),cudaMemcpyDeviceToHost);
            std::ofstream file("ae_RECEIVED.bin",std::ios::binary);
            file.write(reinterpret_cast<const char *>(raw.data()),raw.size()*sizeof(int64_t));
        }
#endif
        
        // 运算逻辑保持不变
        if (idY == 1) {
            bnk1(M, M_out, width, height, channels, out_channels, width / 2);
        } else if (idY == 2) {
            bnk1(M, M_out, width, height, channels, out_channels, 0);
        } else if (idY == 3) { 
			bnk1(M, M_out, width, height, channels, out_channels, 0);
        } else if (idY == 4) {
			bnk1(M, M_out, width, height, channels, out_channels, 0);
        }

        dim3 blockPerGrid2((out_width + threadPerBlock.x - 1) / threadPerBlock.x,
                           (out_height + threadPerBlock.y - 1) / threadPerBlock.y,
                           (out_channels + threadPerBlock.z - 1) / threadPerBlock.z);
        floatToint<<<blockPerGrid2, threadPerBlock>>>(M_out_int, M_out, out_width, out_height, out_channels);
        
        // 发送给下游（下一层 GPU 或 CPU）
        }
        sendMessage(dst_node_x, dst_node_y, idX, idY, output_packet, count*output_values*sizeof(int64_t));
    }
    
    cudaFree(M); cudaFree(M_out);
    cudaFree(input_packet); cudaFree(output_packet);
    return 0;
}
