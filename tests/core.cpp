#include "native.hpp"
#include <cassert>
#include <cmath>
#include <cstdio>
#include <random>
#include <unordered_map>
#include <chrono>
#include <initializer_list>
#include <string>
#include <vector>
using namespace sim;
static uint32_t bits(float x){uint32_t u;std::memcpy(&u,&x,4);return u;}

// A project-style kernel defined outside src/: mixed kinds plus parameters.
static const Registrar wind{"test_wind_vec2",
    [](Rows<Write<Vec2>, Read<float>> rows, float dt, Params p) {
        auto v = rows.col<0>();
        auto mass = rows.col<1>();
        for (size_t i = 0; i < rows.size(); ++i) {
            v[i].x = v[i].x + p[0] / mass[i] * dt;
            v[i].y = v[i].y + p[1] / mass[i] * dt;
        }
    }, 2};
// Copies each row's entity token into an I64 column.
static const Registrar tokens{"test_tokens",
    [](Rows<Write<int64_t>> rows, float, Params) {
        auto out = rows.col<0>();
        for (size_t i = 0; i < rows.size(); ++i) out[i] = rows.ids()[i];
    }};

static bool run(World &w, const char *kernel, std::initializer_list<int> fields, float dt,
                Mask required = 0, Mask exclude = 0, std::vector<float> params = {}) {
    std::vector<int> f(fields);
    return run_native(w, Registry::get().find(kernel), f.data(), int(f.size()), required, exclude,
                      dt, Params{params.data(), params.size()});
}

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
        assert(run(w,"move_f32",{p,v},dt));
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

static void natives(){
    auto &r=Registry::get();
    for(const char *name:{"move_f32","move_vec2","move_vec3","orbit_f32","orbit_vec2","orbit_vec3",
                          "damp_f32","damp_vec2","damp_vec3","test_wind_vec2","test_tokens"})
        assert(r.find(name)>=0);
    assert(r.find("missing")==-1 && r.rejected()==0);
    // A duplicate name disables every definition, whichever registered first.
    // Oversized parameter lists are refused. Both are recorded for reporting.
    Registrar first{"test_dup",[](Rows<Write<float>> rows,float,Params){(void)rows;}};
    assert(first.id>=0 && r.find("test_dup")==first.id && r.problem_of("test_dup")==NO_PROBLEM);
    Registrar second{"test_dup",[](Rows<Write<float>> rows,float,Params){(void)rows;}};
    Registrar third{"test_dup",[](Rows<Write<float>> rows,float,Params){(void)rows;}};
    Registrar greedy{"test_greedy",[](Rows<Write<float>> rows,float,Params){(void)rows;},MAX_PARAMS+1};
    assert(second.id==-1 && third.id==-1 && greedy.id==-1 && r.rejected()==3);
    assert(r.find("test_dup")==-1 && r.at(first.id)==nullptr && r.find("test_greedy")==-1);
    assert(r.problem_of("test_dup")==DUPLICATE_NAME && r.problem_of("test_greedy")==BAD_PARAMS);
    assert(r.problems()==2 && r.problem_of("move_f32")==NO_PROBLEM && r.find("move_f32")>=0);
    // A rejected registration still claims its name, in either order.
    Registrar bad_first{"test_order_a",[](Rows<Write<float>> rows,float,Params){(void)rows;},MAX_PARAMS+1};
    Registrar good_second{"test_order_a",[](Rows<Write<float>> rows,float,Params){(void)rows;}};
    Registrar good_first{"test_order_b",[](Rows<Write<float>> rows,float,Params){(void)rows;}};
    Registrar bad_second{"test_order_b",[](Rows<Write<float>> rows,float,Params){(void)rows;},MAX_PARAMS+1};
    assert(good_second.id==-1 && r.find("test_order_a")==-1 && r.problem_of("test_order_a")==DUPLICATE_NAME);
    assert(good_first.id>=0 && r.find("test_order_b")==-1 && r.problem_of("test_order_b")==DUPLICATE_NAME);
    // Names longer than the bridge's lookup buffer are refused at registration.
    static const std::string at_limit(MAX_NAME,'k'), over_limit(MAX_NAME+1,'k');
    Registrar fits{at_limit.c_str(),[](Rows<Write<float>> rows,float,Params){(void)rows;}};
    Registrar too_long{over_limit.c_str(),[](Rows<Write<float>> rows,float,Params){(void)rows;}};
    assert(fits.id>=0 && r.find(at_limit.c_str())==fits.id);
    assert(too_long.id==-1 && r.problem_of(over_limit.c_str())==LONG_NAME);
    World scratch;
    int x=scratch.define(F32);
    scratch.spawn(bit(x));
    assert(!run_native(scratch,first.id,&x,1,0,0,0.1f,{}));
    const Kernel *move=r.at(r.find("move_vec2"));
    assert(move->term_count==2 && move->terms[0].kind==V2 && move->terms[0].write &&
           move->terms[1].kind==V2 && !move->terms[1].write && move->param_count==0);

    World w;
    int p=w.define(V2),v=w.define(V2),mass=w.define(F32),paused=w.define(TAG),id=w.define(I64);
    Mask body=bit(p)|bit(v)|bit(mass)|bit(id);
    Id a=w.spawn(body), b=w.spawn(body|bit(paused));
    Vec2 start{1.f,2.f}, speed{0.5f,-1.f};
    float heavy=2.f;
    for(Id e:{a,b}){ assert(w.put(e,p,&start) && w.put(e,v,&speed) && w.put(e,mass,&heavy)); }

    // Binding checks: count, kinds, aliasing, parameters and filter overlap.
    assert(!run(w,"move_vec2",{p},0.1f));
    assert(!run(w,"move_vec2",{p,mass},0.1f));
    assert(!run(w,"move_vec2",{p,p},0.1f));
    assert(!run(w,"move_vec2",{p,v},0.1f,0,0,{1.f}));
    assert(!run(w,"damp_vec2",{v},0.1f));
    assert(!run(w,"move_vec2",{p,v},0.1f,0,bit(v)));
    assert(!run(w,"move_vec2",{p,v,mass},0.1f) && !run(w,"move_vec2",{p,63},0.1f));
    assert(!run_native(w,-1,nullptr,0,0,0,0.1f,{}));

    // Movement skips the excluded entity and matches the scalar formula bit for bit.
    assert(run(w,"move_vec2",{p,v},0.25f,0,bit(paused)));
    Vec2 rows[2];
    assert(w.transfer(bit(p),bit(paused),p,rows,1,false));
    assert(bits(rows[0].x)==bits(1.f+0.5f*0.25f) && bits(rows[0].y)==bits(2.f+-1.f*0.25f));
    assert(w.transfer(bit(p)|bit(paused),0,p,rows,1,false));
    assert(bits(rows[0].x)==bits(1.f) && bits(rows[0].y)==bits(2.f));

    // Orbit updates velocity first, then position.
    assert(run(w,"orbit_vec2",{p,v},0.5f,bit(paused)));
    Vec2 pos,vel;
    assert(w.transfer(bit(p)|bit(paused),0,p,&pos,1,false) && w.transfer(bit(v)|bit(paused),0,v,&vel,1,false));
    float vx=0.5f-1.f*0.5f, px=1.f+vx*0.5f;
    assert(bits(vel.x)==bits(vx) && bits(pos.x)==bits(px));

    // Parameters reach the kernel, and damping clamps at zero.
    assert(run(w,"test_wind_vec2",{v,mass},1.f,0,bit(paused),{4.f,-2.f}));
    assert(w.transfer(bit(v),bit(paused),v,&vel,1,false));
    assert(bits(vel.x)==bits(0.5f+4.f/2.f*1.f) && bits(vel.y)==bits(-1.f+-2.f/2.f*1.f));
    assert(run(w,"damp_vec2",{v},1.f,0,0,{5.f}));
    Vec2 both[2];
    assert(w.transfer(bit(v),0,v,both,2,false) && both[0].x==0.f && both[1].y==0.f);

    // Entity tokens arrive in row order.
    assert(run(w,"test_tokens",{id},0.f));
    std::vector<Id> ids(2),copied(2);
    assert(w.transfer(bit(id),0,-1,ids.data(),2,false) && w.transfer(bit(id),0,id,copied.data(),2,false));
    assert(ids==copied);

    // Field codes round-trip and reject stray bits.
    int fields[]={5,0,59}, out[MAX_TERMS];
    assert(decode_fields(encode_fields(fields,3),out)==3 && out[0]==5 && out[1]==0 && out[2]==59);
    assert(decode_fields(-1,out)==-1 && decode_fields(int64_t(1)<<52,out)==-1 && decode_fields(int64_t(9)<<48,out)==-1);
}

static void bulk(){
    World w;
    int x=w.define(F32), tag=w.define(TAG);
    Mask m=bit(x)|bit(tag);
    std::vector<Id> ids(100);
    assert(w.spawn_many(m,ids.size(),ids.data())==100 && w.count(m,0)==100 && w.first_dead(ids.data(),100)==-1);
    std::vector<float> values(100), back(100);
    for(size_t i=0;i<values.size();++i) values[i]=float(i);
    assert(w.put_many(ids.data(),100,x,values.data()));
    assert(w.transfer(m,0,x,back.data(),100,false) && back==values);
    // A dead id, or a field without storage, rejects the whole write.
    assert(w.erase(ids[50]) && w.first_dead(ids.data(),100)==50);
    std::vector<float> poison(100,-1.0f);
    assert(!w.put_many(ids.data(),100,x,poison.data()) && !w.put_many(ids.data(),1,tag,values.data()));
    assert(w.transfer(m,0,x,back.data(),99,false));
    for(size_t i=0;i<99;++i) assert(back[i]>=0.0f);
    // Dead and repeated ids are skipped.
    std::vector<Id> again(ids);
    again.push_back(ids[0]);
    assert(w.erase_many(again.data(),again.size())==99 && w.count(m,0)==0);
    // Short capacity or an invalid mask spawns nothing.
    Id one=0;
    assert(w.spawn_many(m,w.remaining()+1,&one)==0 && one==0 && w.spawn_many(bit(40),1,&one)==0 && w.count(0,0)==0);
}
static bool same(const float *got, std::initializer_list<float> want){
    size_t i=0;
    for(float w : want) if(!(got[i++]==w)) return false;
    return true;
}
static void presentation(){
    World w;
    int p=w.define(V2), q=w.define(V2), d=w.define(V2), a=w.define(F32), k=w.define(F32);
    int p3=w.define(V3), d3=w.define(V3);
    Id e=w.spawn(bit(p)|bit(q)|bit(d)|bit(a)|bit(k));
    const float pos[2]={2,4}, prev[2]={0,0}, dir[2]={0,3}, angle=0, two=2;
    w.put(e,p,pos); w.put(e,q,prev); w.put(e,d,dir); w.put(e,a,&angle); w.put(e,k,&two);
    Mask flat=bit(p)|bit(q)|bit(d)|bit(a)|bit(k);
    float out[12];
    // No options: identity basis at the position.
    assert(w.transforms(p,flat,0,out,8) && same(out,{1,0,0,2, 0,1,0,4}));
    // Halfway from prev, facing +Y, scale 2.
    assert(w.transforms(p,flat,0,out,8,q,d,k,0.5f) && same(out,{0,-2,0,1, 2,0,0,2}));
    // Angle facing: 0 radians keeps +X.
    assert(w.transforms(p,flat,0,out,8,-1,a,-1,1.0f) && same(out,{1,0,0,2, 0,1,0,4}));
    // Wrong kinds, alpha out of range or a short buffer are refused.
    assert(!w.transforms(p,flat,0,out,8,a) && !w.transforms(p,flat,0,out,8,-1,d3) && !w.transforms(p,flat,0,out,8,-1,-1,d));
    assert(!w.transforms(p,flat,0,out,8,q,-1,-1,1.5f) && !w.transforms(p,flat,0,out,8,q,-1,-1,std::nanf("")) && !w.transforms(p,flat,0,out,4));
    // 3D: the mesh's -Z turns toward the direction.
    Id f=w.spawn(bit(p3)|bit(d3));
    const float at[3]={1,2,3}, east[3]={1,0,0}, ahead[3]={0,0,-5}, up[3]={0,2,0}, none[3]={0,0,0};
    w.put(f,p3,at);
    w.put(f,d3,east);
    assert(w.transforms(p3,0,0,out,12,-1,d3) && same(out,{0,0,-1,1, 0,1,0,2, 1,0,0,3}));
    w.put(f,d3,ahead);
    assert(w.transforms(p3,0,0,out,12,-1,d3) && same(out,{1,0,0,1, 0,1,0,2, 0,0,1,3}));
    w.put(f,d3,up);
    assert(w.transforms(p3,0,0,out,12,-1,d3) && same(out,{1,0,0,1, 0,0,-1,2, 0,1,0,3}));
    w.put(f,d3,none);
    assert(w.transforms(p3,0,0,out,12,-1,d3) && same(out,{1,0,0,1, 0,1,0,2, 0,0,1,3}));
}
int main(){
    parity(true); parity(false); churn(); natives(); bulk(); presentation();
    puts("Native PASS: 2 x 600 steps, FMA control, 30000 structural operations, native kernels, bulk operations, transforms");
}
