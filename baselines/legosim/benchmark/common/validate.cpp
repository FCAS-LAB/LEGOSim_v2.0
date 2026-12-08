// Native, untimed correctness checks. Never execute the serial reference in Sniper.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <queue>
#include <stdexcept>
#include <string>
#include <vector>
#include <dirent.h>
#include <random>
template<class T> static std::vector<T> load(const std::string &path,std::size_t count) {
    std::ifstream file(path,std::ios::binary);std::vector<T> result(count);
    if (!file.read(reinterpret_cast<char *>(result.data()),count*sizeof(T)) || file.peek()!=EOF)
        throw std::runtime_error("Invalid reference input/output "+path);
    return result;
}
static void fingerprint(const std::string &label,const std::string &path) {
    std::ifstream file(path,std::ios::binary);uint64_t h=14695981039346656037ULL;unsigned long bytes=0;char c;
    while (file.get(c)) { h^=static_cast<unsigned char>(c);h*=1099511628211ULL;++bytes; }
    std::printf("AE_%s bytes=%lu fnv1a=%016llx\n",label.c_str(),bytes,(unsigned long long)h);
}
static int mlp_reference(const std::string &base) {
    DIR *directory=opendir(base.c_str());if(!directory)throw std::runtime_error("Missing MLP directory");
    std::vector<std::string> names;
    while(auto entry=readdir(directory)){std::string n=entry->d_name;if(n.find("ae_MM_")==0 && n.size()>4 && n.substr(n.size()-4)==".bin")names.push_back(n);}
    closedir(directory);std::sort(names.begin(),names.end());
    double error=0;unsigned mismatches=0;bool finite=true;
    for(const auto &name:names){
        std::ifstream file(base+name,std::ios::binary);int32_t shape[3]={};file.read(reinterpret_cast<char *>(shape),sizeof(shape));
        int r=shape[0],k=shape[1],c=shape[2];if(!file||r<1||k<1||c<1)throw std::runtime_error("Invalid MLP shape");
        std::vector<double> a(r*k),b(k*c),out(r*c);
        file.read(reinterpret_cast<char *>(a.data()),a.size()*sizeof(double));file.read(reinterpret_cast<char *>(b.data()),b.size()*sizeof(double));file.read(reinterpret_cast<char *>(out.data()),out.size()*sizeof(double));if(!file||file.peek()!=EOF)throw std::runtime_error("Incomplete MLP product");
        for(int i=0;i<r;++i)for(int j=0;j<c;++j){double expected=0;for(int q=0;q<k;++q)expected+=a[i*k+q]*b[q*c+j];double e=std::fabs(out[i*c+j]-expected);finite=finite&&std::isfinite(out[i*c+j])&&std::isfinite(expected);error=std::max(error,e);mismatches+=e>1e-9*std::max(1.0,std::fabs(expected));}
    }
    bool passed=names.size()==9 && finite && mismatches==0;
    std::printf("AE_REFERENCE %s MLP products=%zu max_abs_error=%.9g mismatches=%u\n",passed?"PASS":"FAIL",names.size(),error,mismatches);
    return passed?0:2;
}
static int moe_reference(const std::string &base,int dimension,int hidden) {
    std::ifstream file(base+"ae_INPUT.bin",std::ios::binary|std::ios::ate);
    auto bytes=file.tellg();if(bytes<=0 || bytes%(dimension*sizeof(int)))throw std::runtime_error("Invalid MoE input");
    int count=bytes/sizeof(int),tokens=count/dimension;
    auto input=load<int>(base+"ae_INPUT.bin",count),actual=load<int>(base+"ae_OUTPUT.bin",count);
    struct Layer {int in,out;std::vector<int> weights,bias;};
    std::vector<std::vector<Layer>> experts(8);
    for(int e=0;e<8;++e)for(int l=0;l<3;++l){
        Layer layer;layer.in=l==0?dimension:hidden;layer.out=l==2?dimension:hidden;
        std::mt19937 wg(100*(l+1)+e),bg(200*(l+1)+e);std::uniform_int_distribution<int> wd(-2000,2000),bd(-1000,1000);
        layer.weights.resize(layer.in*layer.out);layer.bias.resize(layer.out);
        for(auto &v:layer.weights)v=wd(wg);for(auto &v:layer.bias)v=bd(bg);experts[e].push_back(std::move(layer));
    }
    std::mt19937 gg(42);std::uniform_int_distribution<int> gd(-2000,2000);std::vector<int> gate(dimension*8);
    for(auto &v:gate)v=gd(gg);
    auto dot=[](const std::vector<int> &x,const std::vector<int> &weights,int columns,int column){
        int64_t sum=0;for(std::size_t i=0;i<x.size();++i){int64_t p=int64_t(x[i])*weights[i*columns+column];if(p<INT32_MIN||p>INT32_MAX)throw std::runtime_error("MoE product overflow");sum+=p/10000;}if(sum<INT32_MIN||sum>INT32_MAX)throw std::runtime_error("MoE sum overflow");return int(sum);
    };
    std::vector<int> expected(count,0);
    for(int token=0;token<tokens;++token){
        std::vector<int> x(input.begin()+token*dimension,input.begin()+(token+1)*dimension);
        double scores[8],maximum=-1e9,sum=0;for(int e=0;e<8;++e){scores[e]=dot(x,gate,8,e)/10000.0;maximum=std::max(maximum,scores[e]);}
        for(auto &v:scores){v=std::exp(v-maximum);sum+=v;}
        std::vector<std::pair<double,int>> ranking;for(int e=0;e<8;++e)ranking.push_back({scores[e]/sum,e});
        std::sort(ranking.begin(),ranking.end(),[](const std::pair<double,int> &a,const std::pair<double,int> &b){return a.first>b.first;});
        double selected=ranking[0].first+ranking[1].first;
        for(int choice=0;choice<2;++choice){
            int weight=int(ranking[choice].first/selected*10000),expert=ranking[choice].second;std::vector<int> state(x);
            for(auto &v:state)v=(v*weight)/10000;
            for(int l=0;l<3;++l){const auto &layer=experts[expert][l];std::vector<int> next(layer.out);for(int j=0;j<layer.out;++j){next[j]=dot(state,layer.weights,layer.out,j)+layer.bias[j];if(l<2&&next[j]<=0)next[j]/=100;}state.swap(next);}
            for(int j=0;j<dimension;++j)expected[token*dimension+j]+=state[j];
        }
    }
    unsigned mismatches=0;for(int i=0;i<count;++i)mismatches+=expected[i]!=actual[i];
    fingerprint("INPUT",base+"ae_INPUT.bin");fingerprint("OUTPUT",base+"ae_OUTPUT.bin");
    std::printf("AE_REFERENCE %s MoE tokens=%d mismatches=%u\n",mismatches?"FAIL":"PASS",tokens,mismatches);return mismatches?2:0;
}
static int resnet_reference(const std::string &base) {
    DIR *directory=opendir(base.c_str());if(!directory)throw std::runtime_error("Missing ResNet directory");
    std::vector<std::string> names;
    while(auto entry=readdir(directory)){std::string n=entry->d_name;if(n.find("ae_CONV_")==0 || n.find("ae_ADD_")==0)names.push_back(n);}
    closedir(directory);unsigned convolutions=0,residuals=0,mismatches=0;double error=0;bool finite=true;
    for(const auto &name:names){
        std::ifstream file(base+name,std::ios::binary);
        auto read=[&](std::size_t n){std::vector<float> data(n);if(!file.read(reinterpret_cast<char *>(data.data()),n*sizeof(float)))throw std::runtime_error("Truncated ResNet tensor");return data;};
        std::vector<float> actual,expected;
        if(name.find("ae_CONV_")==0){
            ++convolutions;int32_t shape[9];file.read(reinterpret_cast<char *>(shape),sizeof(shape));
            int w=shape[0],h=shape[1],ic=shape[2],ow=shape[3],oh=shape[4],oc=shape[5],k=shape[6],stride=shape[7],padding=shape[8];
            if(!file||w<1||h<1||ic<1||ow<1||oh<1||oc<1||k<1||stride<1)throw std::runtime_error("Invalid convolution shape");
            auto input=read(w*h*ic),kernel=read(k*k*ic*oc);actual=read(ow*oh*oc);expected.resize(actual.size());int area=ow*oh;
            for(int z=0;z<oc;++z){
                for(int y=0;y<oh;++y)for(int x=0;x<ow;++x){float sum=0;for(int c=0;c<ic;++c)for(int j=0;j<k;++j)for(int i=0;i<k;++i){int xx=x*stride-padding+i,yy=y*stride-padding+j;if(xx>=0&&xx<w&&yy>=0&&yy<h)sum+=input[c*w*h+yy*w+xx]*kernel[z*ic*k*k+c*k*k+j*k+i];}expected[z*area+y*ow+x]=sum;}
                float mean=0,var=0;for(int i=0;i<area;++i)mean+=expected[z*area+i];mean/=area;
                for(int i=0;i<area;++i){float d=expected[z*area+i]-mean;var+=d*d;}float deviation=std::sqrt(var/area);if(deviation<1e-5f)deviation=1;
                for(int i=0;i<area;++i)expected[z*area+i]=std::max(0.0f,(expected[z*area+i]-mean)/deviation);
            }
        }else{
            ++residuals;int32_t n=0;file.read(reinterpret_cast<char *>(&n),sizeof(n));if(!file||n<1)throw std::runtime_error("Invalid residual shape");
            auto a=read(n),b=read(n);actual=read(n);expected.resize(n);for(int i=0;i<n;++i)expected[i]=a[i]+b[i];
        }
        if(file.peek()!=EOF)throw std::runtime_error("Extra ResNet tensor bytes");
        for(std::size_t i=0;i<actual.size();++i){double e=std::fabs(actual[i]-expected[i]);finite=finite&&std::isfinite(actual[i])&&std::isfinite(expected[i]);error=std::max(error,e);mismatches+=e>1e-3*std::max(1.0f,std::fabs(expected[i]));}
    }
    bool passed=convolutions>0&&convolutions==4*residuals&&finite&&mismatches==0;
    std::printf("AE_REFERENCE %s ResNet convolutions=%u residuals=%u max_abs_error=%.9g mismatches=%u\n",passed?"PASS":"FAIL",convolutions,residuals,error,mismatches);return passed?0:2;
}
int main(int argc,char **argv) { try {
    if (argc!=2) throw std::runtime_error("usage: validate PROC_DIRECTORY");
    const std::string base=std::string(argv[1])+"/";std::ifstream info(base+"ae_info.txt");
    std::string name;int n,steps;info>>name>>n>>steps;
    if (!info) {
        DIR *dir=opendir(base.c_str());bool resnet=false,mlp=false;
        if(dir){while(auto entry=readdir(dir)){std::string filename=entry->d_name;resnet=resnet||filename.find("ae_CONV_")==0;mlp=mlp||filename.find("ae_MM_")==0;}closedir(dir);}
        if(resnet)return resnet_reference(base);
        if(mlp)return mlp_reference(base);
        throw std::runtime_error("Missing ae_info.txt/reference captures; workload did not complete");
    }
    if (n<1 || steps<0) throw std::runtime_error("Invalid ae_info.txt");
    if(name=="MoE")return moe_reference(base,n,steps);
    bool passed=false;double error=0;int mismatches=0;
    if (name=="BFS") {
        std::ifstream input(base+"ae_INPUT.bin",std::ios::binary);std::vector<std::vector<int>> edges(n);
        for (auto &row:edges) {int count=0;input.read(reinterpret_cast<char *>(&count),sizeof(count));if (!input || count<0 || count>n) throw std::runtime_error("Invalid adjacency count");row.resize(count);input.read(reinterpret_cast<char *>(row.data()),count*sizeof(int));if (!input) throw std::runtime_error("Truncated adjacency");for (int v:row) if(v<0||v>=n)throw std::runtime_error("Vertex out of range");}
        auto actual=load<int>(base+"ae_OUTPUT.bin",n);std::vector<int> reference(n,-1);std::queue<int> queue;
        if (steps>=n) throw std::runtime_error("Invalid BFS source");reference[steps]=0;queue.push(steps);
        while (!queue.empty()) {int u=queue.front();queue.pop();for(int v:edges[u])if(reference[v]<0){reference[v]=reference[u]+1;queue.push(v);}}
        for(int i=0;i<n;++i)mismatches+=actual[i]!=reference[i];passed=mismatches==0;
    } else {
        auto data=load<float>(base+"ae_INPUT.bin",std::size_t(n)*n);
        auto actual=load<float>(base+"ae_OUTPUT.bin",name=="PDE"?std::size_t(n)*n:n);
        std::vector<float> reference(actual.size(),name=="PDE"?0.0f:1.0f/n),next(reference);
        if (name=="PageRank") {
            for(int step=0;step<steps;++step){std::fill(next.begin(),next.end(),0.15f/n);for(int u=0;u<n;++u)for(int v=0;v<n;++v)next[v]+=0.85f*reference[u]*data[u*n+v];reference.swap(next);}
        } else if (name=="PDE") {
            float h=1.0f/(n-1);
            for(int step=0;step<steps;++step){for(int i=1;i<n-1;++i)for(int j=1;j<n-1;++j){int k=i*n+j;next[k]=(reference[k-n]+reference[k+n]+reference[k-1]+reference[k+1]-h*h*data[k])/4.0f;}reference.swap(next);}
        } else throw std::runtime_error("Unknown reference benchmark");
        bool finite=true;for(std::size_t i=0;i<actual.size();++i){finite=finite&&std::isfinite(actual[i]);error=std::max(error,double(std::fabs(actual[i]-reference[i])));}passed=finite&&error<1e-5;
    }
    fingerprint("INPUT",base+"ae_INPUT.bin");fingerprint("OUTPUT",base+"ae_OUTPUT.bin");
    std::printf("AE_REFERENCE %s %s steps=%d max_abs_error=%.9g mismatches=%d\n",passed?"PASS":"FAIL",name.c_str(),steps,error,mismatches);
    return passed?0:2;
} catch(const std::exception &e){std::cerr<<"AE_REFERENCE FAIL "<<e.what()<<"\n";return 2;} }
