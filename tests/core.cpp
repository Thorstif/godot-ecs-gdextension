#include "../src/world.hpp"
#include <cassert>
#include <cmath>
#include <cstdio>
#include <random>
#include <unordered_map>
#include <chrono>
using namespace sim;
static uint32_t bits(float x){uint32_t u;std::memcpy(&u,&x,4);return u;}

static void parity(bool exact){
    World w;
    int p=w.define(F32),v=w.define(F32);
    constexpr int n=10000;
    for(int i=0;i<n;++i) assert(w.spawn(3));
    std::vector<float> values(n,exact?1.f:1.1f);
    assert(w.transfer(3,0,v,values.data(),n,true));
    uint32_t trace=2166136261u;
    uint32_t fused_trace=trace;
    float dt=exact?1.f/64.f:1.f/60.f;
    float fused=0;
    for(int frame=1;frame<=600;++frame) {
        assert(w.integrate(p,v,dt,0,0));
        assert(w.transfer(3,0,p,values.data(),n,false));
        for(float x:values) assert(bits(x)==bits(values[0]));
        trace=(trace^bits(values[0]))*16777619u;
        fused=std::fma(exact?1.f:1.1f,dt,fused);
        fused_trace=(fused_trace^bits(fused))*16777619u;
        if(!exact && frame==5) {
            assert(bits(values[0])==0x3dbbbbbc);
            assert(bits(fused)==0x3dbbbbbd);
        }
    }
    if(exact) assert(values[0]*n==93750);
    else {
        assert(trace==0x9fc5bab7 && bits(values[0])==0x41300033);
        assert(fused_trace==0x772edead);
    }
}

static void churn(){
    World w;
    w.define(I64); w.define(TAG); w.define(TAG);
    std::mt19937 rng(12345);
    std::unordered_map<Id,Mask> reference;
    std::vector<Id> live;
    for(int step=0;step<30000;++step){
        Mask m=1|(rng()&6);
        if(live.empty() || rng()%3==0){
            Id id=w.spawn(m);
            assert(id>0 && !reference.count(id));
            assert(w.put(id,0,&id));
            live.push_back(id);
            reference[id]=m;
        }else{
            auto i=rng()%live.size();
            Id id=live[i];
            if(rng()%2==0){
                assert(w.erase(id) && !w.erase(id));
                assert(w.mask(id)==-1 && !w.put(id,0,&id));
                live[i]=live.back(); live.pop_back();
                reference.erase(id);
            }else{
                assert(w.change(id,m));
                reference[id]=m;
            }
        }
        if(step%53==0){
            assert(w.count(0,0)==live.size());
            std::vector<Id> ids(live.size()),values(live.size());
            assert(w.transfer(1,0,-1,ids.data(),ids.size(),false));
            assert(w.transfer(1,0,0,values.data(),values.size(),false));
            assert(ids==values);
            for(Id id:ids) assert(w.mask(id)==reference.at(id));
            size_t filtered=0;
            for(const auto &r:reference) if(r.second==3) ++filtered;
            assert(w.count(3,4)==filtered);
        }
    }
    for(int i=3;i<MAX_FIELDS;++i)assert(w.define(TAG)==i);
    assert(w.define(TAG)==-1);
    assert(!w.spawn(-1) && !w.spawn(bit(60)));
}

int main(){
    parity(true); parity(false); churn();
    puts("Native PASS: 2 x 600 steps, FMA control, 30000 structural operations");
}
