#include <stdio.h>
#include <sys/time.h>
#include <cstdlib>
#include <iostream>
#include <vector>
#include <iomanip>
#include <random>
#include <cmath>
#include <algorithm>
#include "MoE_transport.h"
#include "apis_cu.h"
#include "cuda_runtime.h"

#define BLOCK_DIM 16

#ifdef AE_REPRO
const int DRAM_X = 5, DRAM_Y = 4;
#else
const int DRAM_X = 1, DRAM_Y = 1;
#endif

// 分为两组，Group0(横坐标0) 和 Group1(横坐标2)
const std::vector<std::pair<int,int>> GPU_NODES = moe_nodes();
#ifdef AE_REPRO
#define NUM_GPUS AE_GPUS
#define EXPERT_GROUPS AE_MOE_GROUPS
#define EXPERTS_PER_GROUP AE_MOE_EXPERTS_PER_GROUP
#define ADDRESS_STRIDE 32
#else
#define NUM_GPUS 6
#define EXPERT_GROUPS 2
#define EXPERTS_PER_GROUP 4
#define ADDRESS_STRIDE 10
#endif
#define NUM_EXPERTS 8
#define TOP_K 2

int srcX = 0, srcY = 0;
int my_rank = -1;

#define GPU_LOG(msg)                                                                                                              \
    do {                                                                                                                          \
        struct timeval tv;                                                                                                        \
        gettimeofday(&tv, NULL);                                                                                                  \
        char time_buf[64];                                                                                                        \
        strftime(time_buf, sizeof(time_buf), "%H:%M:%S", localtime(&tv.tv_sec));                                                  \
        std::cout << "[GPU-" << my_rank << "][" << time_buf << "." << std::setfill('0') << std::setw(3) << (tv.tv_usec / 1000)    \
                  << "] " << msg << std::endl;                                                                                    \
    } while (0)

struct Matrix {
    int rows, cols;
    std::vector<int> data;
    Matrix() : rows(0), cols(0) {}
    Matrix(int r, int c) : rows(r), cols(c), data(r * c, 0) {}
};

// ========================== DRAM 读写封装 ==========================
void write_dram(unsigned long int addr, const Matrix& m) {
    char is_read = 0;
    unsigned int data_size = 2 * sizeof(int) + m.rows * m.cols * sizeof(int);
    unsigned int head_sz = sizeof(char) + sizeof(unsigned long int) + sizeof(unsigned int);
    unsigned int total_size = head_sz + data_size;

    std::vector<char> host_buf(total_size);
    char* ptr = host_buf.data();
    
    memcpy(ptr, &is_read, sizeof(char)); ptr += sizeof(char);
    memcpy(ptr, &addr, sizeof(unsigned long int)); ptr += sizeof(unsigned long int);
    memcpy(ptr, &data_size, sizeof(unsigned int)); ptr += sizeof(unsigned int);
    
    int r = m.rows, c = m.cols;
    memcpy(ptr, &r, sizeof(int)); ptr += sizeof(int);
    memcpy(ptr, &c, sizeof(int)); ptr += sizeof(int);
    if (m.rows * m.cols > 0) {
        memcpy(ptr, m.data.data(), m.rows * m.cols * sizeof(int));
    }

    char* d_buf;
    cudaMalloc((void**)&d_buf, total_size);
    cudaMemcpy(d_buf, host_buf.data(), total_size, cudaMemcpyHostToDevice);
    sendMessage(DRAM_X, DRAM_Y, srcX, srcY, d_buf, total_size);
    cudaFree(d_buf);
}

// 分两次读取协议的具体实现
Matrix read_dram(unsigned long int addr) {
    char is_read = 1;
    unsigned int head_sz = sizeof(char) + sizeof(unsigned long int) + sizeof(unsigned int);

    // 第一次读取：请求 8 字节获取 rows 和 cols
    unsigned int size_req1 = 8;
    std::vector<char> req1(head_sz);
    char* ptr = req1.data();
    memcpy(ptr, &is_read, sizeof(char)); ptr += sizeof(char);
    memcpy(ptr, &addr, sizeof(unsigned long int)); ptr += sizeof(unsigned long int);
    memcpy(ptr, &size_req1, sizeof(unsigned int));

    char* d_req1;
    cudaMalloc((void**)&d_req1, head_sz);
    cudaMemcpy(d_req1, req1.data(), head_sz, cudaMemcpyHostToDevice);
    sendMessage(DRAM_X, DRAM_Y, srcX, srcY, d_req1, head_sz);
    cudaFree(d_req1);

    char* d_resp1;
    cudaMalloc((void**)&d_resp1, 8);
    receiveMessage(srcX, srcY, DRAM_X, DRAM_Y, d_resp1, 8);
    std::vector<char> resp1(8);
    cudaMemcpy(resp1.data(), d_resp1, 8, cudaMemcpyDeviceToHost);
    cudaFree(d_resp1);

    int rows = *(int*)(resp1.data());
    int cols = *(int*)(resp1.data() + sizeof(int));
    Matrix m;
    m.rows = rows; m.cols = cols;

    // 第二次读取：请求完整数据
    { // Always complete both read phases, including an empty matrix.
        unsigned int size_req2 = 8 + rows * cols * sizeof(int);
        std::vector<char> req2(head_sz);
        ptr = req2.data();
        memcpy(ptr, &is_read, sizeof(char)); ptr += sizeof(char);
        memcpy(ptr, &addr, sizeof(unsigned long int)); ptr += sizeof(unsigned long int);
        memcpy(ptr, &size_req2, sizeof(unsigned int));

        char* d_req2;
        cudaMalloc((void**)&d_req2, head_sz);
        cudaMemcpy(d_req2, req2.data(), head_sz, cudaMemcpyHostToDevice);
        sendMessage(DRAM_X, DRAM_Y, srcX, srcY, d_req2, head_sz);
        cudaFree(d_req2);

        char* d_resp2;
        cudaMalloc((void**)&d_resp2, size_req2);
        receiveMessage(srcX, srcY, DRAM_X, DRAM_Y, d_resp2, size_req2);
        std::vector<char> resp2(size_req2);
        cudaMemcpy(resp2.data(), d_resp2, size_req2, cudaMemcpyDeviceToHost);
        cudaFree(d_resp2);

        m.data.resize(rows * cols);
        memcpy(m.data.data(), resp2.data() + 8, rows * cols * sizeof(int));
    }
    return m;
}

// ========================== P2P 通信封装 ==========================
void send_matrix_p2p(int destX, int destY, const Matrix& m) {
    int info[2] = {m.rows, m.cols};
    int *d_info;
    cudaMalloc((void**)&d_info, 2 * sizeof(int));
    cudaMemcpy(d_info, info, 2 * sizeof(int), cudaMemcpyHostToDevice);
    sendMessage(destX, destY, srcX, srcY, d_info, 2 * sizeof(int));
    
    if (m.rows * m.cols > 0) {
        int *d_data;
        cudaMalloc((void**)&d_data, m.rows * m.cols * sizeof(int));
        cudaMemcpy(d_data, m.data.data(), m.rows * m.cols * sizeof(int), cudaMemcpyHostToDevice);
        sendMessage(destX, destY, srcX, srcY, d_data, m.rows * m.cols * sizeof(int));
        cudaFree(d_data);
    }
    cudaFree(d_info);
}

Matrix receive_matrix_p2p(int sourceX, int sourceY) {
    int *d_info;
    cudaMalloc((void**)&d_info, 2 * sizeof(int));
    receiveMessage(srcX, srcY, sourceX, sourceY, d_info, 2 * sizeof(int));
    
    int info[2];
    cudaMemcpy(info, d_info, 2 * sizeof(int), cudaMemcpyDeviceToHost);
    cudaFree(d_info);
    
    Matrix m;
    m.rows = info[0]; m.cols = info[1];
    if (m.rows * m.cols > 0) {
        m.data.resize(m.rows * m.cols);
        int *d_data;
        cudaMalloc((void**)&d_data, m.rows * m.cols * sizeof(int));
        receiveMessage(srcX, srcY, sourceX, sourceY, d_data, m.rows * m.cols * sizeof(int));
        cudaMemcpy(m.data.data(), d_data, m.rows * m.cols * sizeof(int), cudaMemcpyDeviceToHost);
        cudaFree(d_data);
    }
    return m;
}

// ========================== CUDA Kernels & Ops ==========================
__global__ void matrix_mul_gpu(int *M, int *N, int *P, int widthA, int heightA, int widthB) {
    int i = threadIdx.x + blockDim.x * blockIdx.x;
    int j = threadIdx.y + blockDim.y * blockIdx.y;
    if (i < widthB && j < heightA) {
        int sum = 0;
        for (int k = 0; k < widthA; k++) sum += (M[j * widthA + k] * N[k * widthB + i]) / 10000;
        P[j * widthB + i] = sum;
    }
}
__global__ void add_bias_gpu(int *mat, int *bias, int rows, int cols) {
    int idx = threadIdx.x + blockDim.x * blockIdx.x;
    if (idx < rows * cols) mat[idx] += bias[idx % cols];
}
__global__ void leaky_relu_gpu(int *mat, int size) {
    int idx = threadIdx.x + blockDim.x * blockIdx.x;
    if (idx < size && mat[idx] <= 0) mat[idx] /= 100;
}

Matrix mat_mult_int(const Matrix &A, const Matrix &B) {
    if(A.rows == 0 || B.cols == 0) return Matrix();
    Matrix C(A.rows, B.cols);
    int *d_A, *d_B, *d_C;
    cudaMalloc(&d_A, A.data.size() * sizeof(int));
    cudaMalloc(&d_B, B.data.size() * sizeof(int));
    cudaMalloc(&d_C, C.data.size() * sizeof(int));
    cudaMemcpy(d_A, A.data.data(), A.data.size() * sizeof(int), cudaMemcpyHostToDevice);
    cudaMemcpy(d_B, B.data.data(), B.data.size() * sizeof(int), cudaMemcpyHostToDevice);

    dim3 threadPerBlock(BLOCK_DIM, BLOCK_DIM);
    dim3 blockNumber((B.cols + threadPerBlock.x - 1) / threadPerBlock.x, (A.rows + threadPerBlock.y - 1) / threadPerBlock.y);
    matrix_mul_gpu<<<blockNumber, threadPerBlock>>>(d_A, d_B, d_C, A.cols, A.rows, B.cols);
    cudaDeviceSynchronize();

    cudaMemcpy(C.data.data(), d_C, C.data.size() * sizeof(int), cudaMemcpyDeviceToHost);
    cudaFree(d_A); cudaFree(d_B); cudaFree(d_C);
    return C;
}

Matrix add_bias_int(const Matrix &A, const std::vector<int> &b) {
    if(A.rows == 0) return A;
    Matrix C = A;
    int *d_A, *d_b;
    cudaMalloc(&d_A, A.data.size() * sizeof(int));
    cudaMalloc(&d_b, b.size() * sizeof(int));
    cudaMemcpy(d_A, A.data.data(), A.data.size() * sizeof(int), cudaMemcpyHostToDevice);
    cudaMemcpy(d_b, b.data(), b.size() * sizeof(int), cudaMemcpyHostToDevice);

    int num_blocks = (A.data.size() + BLOCK_DIM * BLOCK_DIM - 1) / (BLOCK_DIM * BLOCK_DIM);
    add_bias_gpu<<<num_blocks, BLOCK_DIM * BLOCK_DIM>>>(d_A, d_b, A.rows, A.cols);
    cudaDeviceSynchronize();

    cudaMemcpy(C.data.data(), d_A, C.data.size() * sizeof(int), cudaMemcpyDeviceToHost);
    cudaFree(d_A); cudaFree(d_b);
    return C;
}

Matrix activate_int(const Matrix &x) {
    if(x.rows == 0) return x;
    Matrix out = x;
    int *d_x;
    cudaMalloc(&d_x, x.data.size() * sizeof(int));
    cudaMemcpy(d_x, x.data.data(), x.data.size() * sizeof(int), cudaMemcpyHostToDevice);

    int num_blocks = (x.data.size() + BLOCK_DIM * BLOCK_DIM - 1) / (BLOCK_DIM * BLOCK_DIM);
    leaky_relu_gpu<<<num_blocks, BLOCK_DIM * BLOCK_DIM>>>(d_x, x.data.size());
    cudaDeviceSynchronize();

    cudaMemcpy(out.data.data(), d_x, x.data.size() * sizeof(int), cudaMemcpyDeviceToHost);
    cudaFree(d_x);
    return out;
}

Matrix generate_weights(int rows, int cols, int seed) {
    std::mt19937 gen(seed);
    std::uniform_int_distribution<> dist(-2000, 2000); 
    Matrix w(rows, cols);
    for (int i = 0; i < rows * cols; ++i) w.data[i] = dist(gen);
    return w;
}

std::vector<int> generate_bias(int cols, int seed) {
    std::mt19937 gen(seed);
    std::uniform_int_distribution<> dist(-1000, 1000);
    std::vector<int> b(cols);
    for (int i = 0; i < cols; ++i) b[i] = dist(gen);
    return b;
}

// 专家单层计算封装：限制只计算分配到该组的具体几个专家
Matrix compute_layer(const Matrix& input_mat, int base_expert, const std::vector<Matrix>& W, const std::vector<std::vector<int>>& B, int in_d, int out_d, bool apply_act) {
    Matrix output_mat(0, 3 + out_d); 
    for (int i = 0; i < EXPERTS_PER_GROUP; ++i) { // 每组固定 4 个专家
        int e = base_expert + i;
        Matrix X_e(0, in_d);
        std::vector<std::pair<int, int>> meta; 
        
        for (int r = 0; r < input_mat.rows; ++r) {
            if (input_mat.data[r * input_mat.cols + 2] == e) {
                meta.push_back({input_mat.data[r * input_mat.cols + 0], input_mat.data[r * input_mat.cols + 1]});
                for (int d = 0; d < in_d; ++d) X_e.data.push_back(input_mat.data[r * input_mat.cols + 3 + d]);
                X_e.rows++;
            }
        }
        
        if (X_e.rows > 0) {
            Matrix Y_e = mat_mult_int(X_e, W[i]); // 这里传入 W[i]
            Y_e = add_bias_int(Y_e, B[i]);
            if (apply_act) Y_e = activate_int(Y_e);
            
            for (int r = 0; r < Y_e.rows; ++r) {
                output_mat.data.push_back(meta[r].first);
                output_mat.data.push_back(meta[r].second);
                output_mat.data.push_back(e);
                for (int d = 0; d < out_d; ++d) output_mat.data.push_back(Y_e.data[r * out_d + d]);
                output_mat.rows++;
            }
        }
    }
    return output_mat;
}

// ========================== 主函数 ==========================
int main(int argc, char **argv) {
    if (argc < 3) return 1;
    srcX = atoi(argv[1]); srcY = atoi(argv[2]);
    for (int i = 0; i < NUM_GPUS; ++i) {
        if (GPU_NODES[i].first == srcX && GPU_NODES[i].second == srcY) my_rank = i;
    }
    
    int group_id = my_rank / 3;  
    int layer_id = my_rank % 3;  // 0 -> L1, 1 -> L2, 2 -> L3
    int base_expert = group_id * EXPERTS_PER_GROUP; // Group 0 负责 0~3, Group 1 负责 4~7
    
    GPU_LOG("Worker STARTING | Group=" + std::to_string(group_id) + " | Layer=" + std::to_string(layer_id+1));

    // ================== 1. Gating & Dispatch阶段 ==================
    if(my_rank<0)return 2;
    const bool direct=moe_direct(),local=moe_domains();
    const int first_rank=local?(my_rank/6)*6:0,last_rank=local?first_rank+6:NUM_GPUS;
    const int first_group=local?first_rank/3:0,last_group=local?first_group+2:EXPERT_GROUPS;
    const auto cpu=moe_cpu(local?my_rank/6:0);
    const int in_dim=16;
#ifdef AE_REPRO
    const int hidden_dim=320,full_chunk=AE_MOE_BATCH/NUM_GPUS;
#elif defined(AE_SMOKE)
    const int hidden_dim=8,full_chunk=1;
#else
    const int hidden_dim=160,full_chunk=4;
#endif
    Matrix gate_w=generate_weights(in_dim,NUM_EXPERTS,42);
    // ================== 2. 准备专家当前层的参数 ==================
    int in_d = (layer_id == 0) ? in_dim : hidden_dim;
    int out_d = (layer_id == 2) ? in_dim : hidden_dim;
    std::vector<Matrix> W(EXPERTS_PER_GROUP); // 每个GPU仅分配它组内的4个专家
    std::vector<std::vector<int>> B(EXPERTS_PER_GROUP);
    for (int i = 0; i < EXPERTS_PER_GROUP; ++i) {
        int e = base_expert + i;
        W[i] = generate_weights(in_d, out_d, 100 * (layer_id + 1) + e);
        B[i] = generate_bias(out_d, 200 * (layer_id + 1) + e);
    }

    const int micro=direct && moe_microbatch()?std::min(full_chunk,moe_microbatch()):full_chunk;
    for(int wave_start=0;wave_start<(direct?full_chunk:1);wave_start+=micro) {
    Matrix local_tokens=direct?receive_matrix_p2p(cpu.first,cpu.second):read_dram(10+my_rank);
    const int local_num_tokens=local_tokens.rows;
    if(local_tokens.cols!=in_dim || (direct && local_num_tokens!=std::min(micro,full_chunk-wave_start)))return 2;
    Matrix gate_logits = mat_mult_int(local_tokens, gate_w);
    
    std::vector<Matrix> dispatch_buffers(EXPERT_GROUPS);
    for (auto &buffer : dispatch_buffers) buffer.cols = 3 + in_dim;

    int start_idx = direct?my_rank*full_chunk+wave_start:my_rank*local_num_tokens;

    for (int i = 0; i < local_num_tokens; ++i) {
        std::vector<double> probs(NUM_EXPERTS);
        double max_val = -1e9;
        for (int e = 0; e < NUM_EXPERTS; ++e) {
            double val = gate_logits.data[i * NUM_EXPERTS + e] / 10000.0;
            if (val > max_val) max_val = val;
        }
        
        double sum_exp = 0;
        for (int e = 0; e < NUM_EXPERTS; ++e) {
            probs[e] = std::exp((gate_logits.data[i * NUM_EXPERTS + e] / 10000.0) - max_val);
            sum_exp += probs[e];
        }
        
        std::vector<std::pair<double, int>> expert_probs(NUM_EXPERTS);
        for (int e = 0; e < NUM_EXPERTS; ++e) expert_probs[e] = {probs[e] / sum_exp, e};
        std::sort(expert_probs.begin(), expert_probs.end(), [](auto& a, auto& b){ return a.first > b.first; });

        double topk_sum = 0;
        for(int k = 0; k < TOP_K; ++k) topk_sum += expert_probs[k].first;

        for(int k = 0; k < TOP_K; ++k) {
            int target_expert = expert_probs[k].second;
            int target_group = target_expert / EXPERTS_PER_GROUP;
            int w_int = (int)((expert_probs[k].first / topk_sum) * 10000);

            dispatch_buffers[target_group].data.push_back(my_rank);           
            dispatch_buffers[target_group].data.push_back(start_idx + i);     
            dispatch_buffers[target_group].data.push_back(target_expert);     
            
            for(int d = 0; d < in_dim; ++d) {
                int val = local_tokens.data[i * in_dim + d];
                dispatch_buffers[target_group].data.push_back((val * w_int) / 10000);
            }
            dispatch_buffers[target_group].rows++;
        }
    }

    Matrix direct_gathered(0,3+in_dim);
    if(direct) {
        // One deterministic sender/receiver order prevents blocking all-to-all
        // cycles; self-transfers stay local. Empty real messages retain headers.
        if(local) for(int g=0;g<EXPERT_GROUPS;++g)
            if((g<first_group || g>=last_group) && dispatch_buffers[g].rows) {
                std::fprintf(stderr,"token escaped declared expert domain\n");return 2;
            }
        for(int i=first_rank;i<last_rank;++i) for(int g=first_group;g<last_group;++g) {
            const int head=g*3;Matrix message;
            if(my_rank==i && my_rank==head) message=dispatch_buffers[g];
            else if(my_rank==i) {auto xy=GPU_NODES[head];send_matrix_p2p(xy.first,xy.second,dispatch_buffers[g]);}
            else if(my_rank==head) {auto xy=GPU_NODES[i];message=receive_matrix_p2p(xy.first,xy.second);}
            if(my_rank==head) {
                direct_gathered.data.insert(direct_gathered.data.end(),message.data.begin(),message.data.end());
                direct_gathered.rows+=message.rows;
            }
        }
    } else for(int g=0;g<EXPERT_GROUPS;++g)
        write_dram(1000 + my_rank * ADDRESS_STRIDE + g, dispatch_buffers[g]);
    std::vector<Matrix> return_buffers(NUM_GPUS);

    // ================== 3. Pipeline Expert Computation ==================
    if (layer_id == 0) { // --------------- L1 阶段 ---------------
        Matrix gathered=direct?direct_gathered:Matrix(0,3+in_dim);
        if(!direct) for (int i = 0; i < NUM_GPUS; ++i) {
            Matrix m = read_dram(1000 + i * ADDRESS_STRIDE + group_id);
            if (m.rows > 0) {
                gathered.data.insert(gathered.data.end(), m.data.begin(), m.data.end());
                gathered.rows += m.rows;
            }
        }
        
        Matrix out_L1 = compute_layer(gathered, base_expert, W, B, in_dim, hidden_dim, true);
        
        // P2P 直传下一层
        int destX = GPU_NODES[my_rank + 1].first, destY = GPU_NODES[my_rank + 1].second;
        send_matrix_p2p(destX, destY, out_L1);

    } else if (layer_id == 1) { // --------------- L2 阶段 ---------------
        int srcX_node = GPU_NODES[my_rank - 1].first, srcY_node = GPU_NODES[my_rank - 1].second;
        Matrix gathered = receive_matrix_p2p(srcX_node, srcY_node);
        
        Matrix out_L2 = compute_layer(gathered, base_expert, W, B, hidden_dim, hidden_dim, true);
        
        // P2P 直传下一层
        int destX = GPU_NODES[my_rank + 1].first, destY = GPU_NODES[my_rank + 1].second;
        send_matrix_p2p(destX, destY, out_L2);

    } else if (layer_id == 2) { // --------------- L3 阶段 ---------------
        int srcX_node = GPU_NODES[my_rank - 1].first, srcY_node = GPU_NODES[my_rank - 1].second;
        Matrix gathered = receive_matrix_p2p(srcX_node, srcY_node);
        
        Matrix out_L3 = compute_layer(gathered, base_expert, W, B, hidden_dim, in_dim, false);
        
        // 写回 DRAM 准备 Combine
        // Return payloads remain in this L3 simlet until the direct combine.
        for (int i=0; i<NUM_GPUS; i++) return_buffers[i].cols = 1 + in_dim;
        
        for (int r = 0; r < out_L3.rows; ++r) {
            int sender_rank = out_L3.data[r * out_L3.cols + 0];
            return_buffers[sender_rank].data.push_back(out_L3.data[r * out_L3.cols + 1]); 
            for (int d = 0; d < in_dim; ++d) {
                return_buffers[sender_rank].data.push_back(out_L3.data[r * out_L3.cols + 3 + d]);
            }
            return_buffers[sender_rank].rows++;
        }
        
        if(!direct) for (int i = 0; i < NUM_GPUS; ++i) {
            write_dram(2000 + my_rank * ADDRESS_STRIDE + i, return_buffers[i]);
        }
    }

    // ================== 4. Combine Phase ==================
    Matrix Final_Y(local_num_tokens, in_dim);

    
    for (int g=first_group;g<last_group;++g) {
        const int tail=g*3+2;Matrix partial_back;
        if(direct) {
            for(int i=first_rank;i<last_rank;++i) {
                if(my_rank==tail && my_rank==i)partial_back=return_buffers[i];
                else if(my_rank==tail){auto xy=GPU_NODES[i];send_matrix_p2p(xy.first,xy.second,return_buffers[i]);}
                else if(my_rank==i){auto xy=GPU_NODES[tail];partial_back=receive_matrix_p2p(xy.first,xy.second);}
            }
        } else partial_back=read_dram(2000+tail*ADDRESS_STRIDE+my_rank);
        for(int r=0;r<partial_back.rows;++r) {
            const int index=partial_back.data[r*partial_back.cols]-start_idx;
            if(index<0 || index>=local_num_tokens)return 2;
            for(int d=0;d<in_dim;++d)Final_Y.data[index*in_dim+d]+=partial_back.data[r*partial_back.cols+1+d];
        }
    }
    if(direct)send_matrix_p2p(cpu.first,cpu.second,Final_Y);
    else write_dram(3000 + my_rank, Final_Y);

    } // Same tokens/experts, streamed in bounded microbatches.
    GPU_LOG("Worker EXIT SUCCESS");
    return 0;
}
