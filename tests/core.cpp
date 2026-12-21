#include "native.hpp"
#include <cassert>
#include <cmath>
#include <cstdio>
#include <random>
#include <unordered_map>
#include <chrono>
#include <algorithm>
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

// Sums a column into a resource across every matching table.
static const Registrar total{"test_total",
    [](Rows<Read<float>> rows, float, Params, Res<Write<float>> sum) {
        auto x = rows.col<0>();
        for (size_t i = 0; i < rows.size(); ++i) sum.get<0>() = sum.get<0>() + x[i];
    }};
// Grids and resources together: counts other entities within a resource radius.
static const Registrar crowd{"test_crowd",
    [](Rows<Write<int32_t>, Read<Vec2>> rows, float, Params, Grids g, Res<Read<float>, Write<int64_t>> r) {
        auto n = rows.col<0>();
        auto p = rows.col<1>();
        for (size_t i = 0; i < rows.size(); ++i) {
            n[i] = 0;
            g[0].near(p[i], r.get<0>(), [&](const Neighbor &hit) { if (hit.id != rows.ids()[i]) ++n[i]; });
            r.get<1>() += n[i];
        }
    }, 0, 1};

// Every command kind: rows with hp below zero die, hp of exactly one spawn a
// copy at their position, emit an event, tag themselves and gain 10 hp.
static const Registrar commanding{"test_commands",
    [](Rows<Read<float>, Read<Vec2>> rows, float, Params,
       Commands<Spawn<Vec2>, Event<Vec2, int64_t>, Tag, Field<float>> cmd) {
        auto hp = rows.col<0>();
        auto p = rows.col<1>();
        for (size_t i = 0; i < rows.size(); ++i) {
            const Id id = rows.ids()[i];
            if (hp[i] < 0) { cmd.destroy(id); cmd.destroy(id); cmd.add<3>(id, 1.0f); }
            if (hp[i] == 1) {
                cmd.spawn<0>(p[i]);
                cmd.emit<1>(p[i], id);
                cmd.tag<2>(id);
                cmd.add<3>(id, 10.0f);
            }
        }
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
    // Too many grids, or grids without a Grids argument, are refused as well.
    Registrar crowded{"test_crowded",[](Rows<Read<float>>,float,Params,Grids){},0,MAX_KERNEL_GRIDS+1};
    Registrar gridless{"test_gridless",[](Rows<Read<float>>,float,Params){},0,1};
    assert(crowded.id==-1 && r.problem_of("test_crowded")==BAD_GRIDS);
    assert(gridless.id==-1 && r.problem_of("test_gridless")==BAD_GRIDS);
    // Every problem has report text of its own; anything else gets the fallback.
    for(int a=1;a<PROBLEM_COUNT;++a){
        assert(std::strcmp(problem_text(a),problem_text(NO_PROBLEM))!=0);
        for(int b=1;b<a;++b) assert(std::strcmp(problem_text(a),problem_text(b))!=0);
    }
    assert(std::strcmp(problem_text(PROBLEM_COUNT),problem_text(-1))==0);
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
// Bulk spawning must leave exactly what one spawn at a time does: the same
// slots reused in the same order, zeroed values and every kind kept on moves.
static void storage(){
    const Mask low=(Mask(1)<<43)-1; // A token without its world's serial.
    World one, many;
    int f[KINDS];
    for(int k=TAG;k<KINDS;++k) {f[k]=one.define(k); assert(many.define(k)==f[k]);}
    const Mask all=bit(KINDS)-1;
    std::vector<Id> a(40), b(40);
    for(Id &id:a) id=one.spawn(all);
    assert(many.spawn_many(all,b.size(),b.data())==b.size());
    for(size_t i=0;i<a.size();i+=3) assert(one.erase(a[i]) && many.erase(b[i]));
    a.assign(60,0); b.assign(60,0); // More than were freed, so both paths run.
    for(Id &id:a) id=one.spawn(all);
    assert(many.spawn_many(all,b.size(),b.data())==b.size());
    for(size_t i=0;i<a.size();++i) assert((a[i]&low)==(b[i]&low) && many.mask(b[i])==all);
    assert(many.populate(all,5) && many.count(all,0)==91 && many.populate(all,0));
    assert(!many.populate(bit(KINDS),1) && !many.populate(all,many.remaining()+1) && many.count(0,0)==91);
    // A value of each kind survives moves between tables and rows swapped into
    // a hole; a field added back starts at zero.
    const Bytes marks[12]={1,2,3,4,5,6,7,8,9,10,11,12}, zeros[12]{};
    const Id id=b[7];
    for(int k=I32;k<KINDS;++k) assert(many.put(id,f[k],marks));
    assert(many.change(id,all&~bit(f[I64])) && many.erase(b[59]) && many.erase(b[0]) && many.change(id,all));
    for(int k=I32;k<KINDS;++k) {
        const Bytes *at=many.find(id,f[k]);
        assert(at && std::memcmp(at,k==I64 ? zeros : marks,width[k])==0);
    }
    assert(!many.find(id,f[TAG]) && !many.find(id,-1) && !many.find(id,KINDS) && !many.find(b[0],f[I32]));
    assert(many.change(id,bit(f[TAG])) && !many.find(id,f[F32]));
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
// Every grid query must return exactly the entities a full scan finds, once each.
static void grids(){
    std::mt19937 rng(7);
    for(int dim : {2,3}) {
        World w;
        const int kind=dim==2 ? V2 : V3;
        int p=w.define(kind), team=w.define(I32), skip=w.define(TAG), other=w.define(F32);
        std::vector<Id> ids;
        std::uniform_real_distribution<float> spread(-60.0f,60.0f), coin(0.0f,1.0f);
        for(int i=0;i<3000;++i) {
            Mask m=bit(p)|bit(team);
            if(i%7==0) m|=bit(skip);
            if(i%5==0) m|=bit(other);
            Id id=w.spawn(m);
            float v[3]={spread(rng),spread(rng),spread(rng)};
            if(i%11==0) v[0]=std::floor(v[0]); // Exact cell boundaries.
            int32_t k=i%3;
            w.put(id,p,v); w.put(id,team,&k);
            ids.push_back(id);
        }
        // A few clustered and coincident points, and one non-finite position left out.
        for(int i=0;i<40;++i) {
            Id id=w.spawn(bit(p)|bit(team));
            float v[3]={1.5f,1.5f,1.5f};
            int32_t k=7;
            w.put(id,p,v); w.put(id,team,&k);
        }
        Id bad=w.spawn(bit(p)|bit(team));
        const float nan[3]={std::nanf(""),0,0};
        w.put(bad,p,nan);
        Grid g;
        assert(!g.configure(w,team,-1,0,0,1.0f) && !g.configure(w,p,other,0,0,1.0f) && !g.configure(w,p,-1,0,0,0.0f) &&
               !g.configure(w,p,-1,0,0,-1.0f) && !g.configure(w,p,-1,0,bit(p),1.0f) && !g.configure(w,p,-1,0,0,std::nanf("")));
        assert(g.configure(w,p,team,0,bit(skip),4.0f) && !g.built());
        size_t expected=w.count(bit(p)|bit(team),bit(skip))-1; // Minus the NaN entity.
        assert(g.build(w)==int64_t(expected) && g.size()==expected && g.built());
        auto brute=[&](const float *q,float r){
            std::vector<std::pair<Id,int32_t>> out;
            float r2=r*r;
            w.visit(bit(p)|bit(team),bit(skip),bit(p)|bit(team),[&](const Block &b){
                for(size_t row=0;row<b.count;++row) {
                    float v[3]={0,0,0};
                    std::memcpy(v,b.col[p]+row*dim*4,dim*4);
                    if(!std::isfinite(v[0])) continue;
                    float d2=0;
                    for(int a=0;a<dim;++a) {float d=v[a]-q[a]; d2=d2+d*d;}
                    int32_t k;
                    std::memcpy(&k,b.col[team]+row*4,4);
                    if(d2<=r2) out.push_back({static_cast<const Id*>(b.ids)[row],k});
                }
            });
            std::sort(out.begin(),out.end());
            return out;
        };
        const float radii[]={0.0f,0.5f,3.9f,4.0f,10.0f,37.0f,500.0f,1e30f};
        for(int trial=0;trial<400;++trial) {
            float q[3]={spread(rng)*1.2f,spread(rng)*1.2f,dim==3 ? spread(rng)*1.2f : 0.0f};
            if(trial%9==0) for(float &c : q) c=std::floor(c);
            if(trial%50==0) {q[0]=1.5f; q[1]=1.5f; q[2]=dim==3 ? 1.5f : 0.0f;}
            float r=radii[trial%8];
            std::vector<std::pair<Id,int32_t>> got;
            g.near(q,r,[&](const Neighbor &n){
                float d2=0;
                const float np[3]={n.p.x,n.p.y,n.p.z};
                for(int a=0;a<dim;++a) {float d=np[a]-q[a]; d2=d2+d*d;}
                assert(bits(d2)==bits(n.d2) && (dim==3 || n.p.z==0.0f));
                got.push_back({n.id,n.key});
            });
            std::sort(got.begin(),got.end());
            assert(got==brute(q,r));
        }
        // Rejected queries report nothing.
        int calls=0;
        const float zero[3]={0,0,0}, inf[3]={INFINITY,0,0};
        g.near(zero,-1.0f,[&](const Neighbor&){++calls;});
        g.near(zero,std::nanf(""),[&](const Neighbor&){++calls;});
        g.near(inf,5.0f,[&](const Neighbor&){++calls;});
        assert(calls==0);
        // Rebuilding the same world gives the same order; moved entities follow.
        std::vector<Id> first, second;
        g.near(zero,30.0f,[&](const Neighbor &n){first.push_back(n.id);});
        g.build(w);
        g.near(zero,30.0f,[&](const Neighbor &n){second.push_back(n.id);});
        assert(first==second && !first.empty());
        const float far[3]={1000,1000,1000};
        w.put(ids[1],p,far);
        g.build(w);
        std::vector<Id> moved;
        g.near(far,0.0f,[&](const Neighbor &n){moved.push_back(n.id);});
        assert(moved==std::vector<Id>{ids[1]});
    }
    // Cells past the coordinate limit clamp to the outermost one, on both sides.
    {
        World far;
        int p=far.define(V2);
        std::vector<Id> ids;
        for(float x : {-3e38f,-2e9f,-0.5f,-0.0f,0.5f,2e9f,3e38f}) {
            ids.push_back(far.spawn(bit(p)));
            const Vec2 at{x,-1.0f};
            far.put(ids.back(),p,&at);
        }
        Grid g;
        assert(g.configure(far,p,-1,0,0,0.5f) && g.build(far)==7);
        auto found=[&](float x,float r){
            std::vector<Id> out;
            g.near(Vec2{x,-1.0f},r,[&](const Neighbor &n){out.push_back(n.id);});
            std::sort(out.begin(),out.end());
            return out;
        };
        assert(found(-3e38f,1.0f)==std::vector<Id>{ids[0]} && found(-2e9f,1.0f)==std::vector<Id>{ids[1]});
        assert(found(2e9f,1.0f)==std::vector<Id>{ids[5]} && found(3e38f,1.0f)==std::vector<Id>{ids[6]});
        assert((found(0.0f,0.5f)==std::vector<Id>{ids[2],ids[3],ids[4]}));
    }
    // An empty world builds an empty grid.
    World w;
    int p=w.define(V2);
    Grid g;
    assert(g.configure(w,p,-1,0,0,1.0f) && g.build(w)==0 && g.size()==0);
    int calls=0;
    g.near(Vec2{0,0},1e30f,[&](const Neighbor&){++calls;});
    assert(calls==0);
}

// A grid kernel against the same push computed by a full scan.
static void separation(){
    World w;
    int p=w.define(V2), v=w.define(V2);
    std::mt19937 rng(11);
    std::uniform_real_distribution<float> spread(-20.0f,20.0f);
    std::vector<Id> ids;
    for(int i=0;i<1500;++i) {
        Id id=w.spawn(bit(p)|bit(v));
        Vec2 at{spread(rng),spread(rng)}, still{0,0};
        if(i==3) at=Vec2{0,0};
        if(i==4) at=Vec2{0,0}; // Coincident with 3: adds no push.
        w.put(id,p,&at); w.put(id,v,&still);
        ids.push_back(id);
    }
    Grid g;
    assert(g.configure(w,p,-1,0,0,1.5f) && g.build(w)==1500);
    std::vector<float> params={1.5f,2.0f};
    const Grid *bound[]={&g};
    int fields[]={v,p};
    const int id=Registry::get().find("separate_vec2");
    assert(id>=0 && Registry::get().at(id)->grid_count==1);
    // Wrong grid counts and unbuilt grids are refused.
    Grid unbuilt;
    assert(unbuilt.configure(w,p,-1,0,0,1.5f));
    const Grid *idle[]={&unbuilt};
    assert(!run_native(w,id,fields,2,0,0,0.5f,Params{params.data(),2}));
    assert(!run_native(w,id,fields,2,0,0,0.5f,Params{params.data(),2},Grids{idle,1}));
    const Grid *two[]={&g,&g};
    assert(!run_native(w,id,fields,2,0,0,0.5f,Params{params.data(),2},Grids{two,2}));
    assert(run_native(w,id,fields,2,0,0,0.5f,Params{params.data(),2},Grids{bound,1}));
    // strength * dt is 1, so each velocity equals its summed push.
    std::vector<Vec2> pos(1500), vel(1500);
    assert(w.transfer(bit(p)|bit(v),0,p,pos.data(),1500,false));
    assert(w.transfer(bit(p)|bit(v),0,v,vel.data(),1500,false));
    for(size_t i=0;i<1500;++i) {
        double sx=0, sy=0;
        for(size_t j=0;j<1500;++j) {
            if(i==j) continue;
            double dx=double(pos[i].x)-pos[j].x, dy=double(pos[i].y)-pos[j].y, d=std::sqrt(dx*dx+dy*dy);
            if(d>0 && d<=1.5) {sx+=dx*(1-d/1.5)/d; sy+=dy*(1-d/1.5)/d;}
        }
        assert(std::fabs(vel[i].x-sx)<1e-3 && std::fabs(vel[i].y-sy)<1e-3);
    }
}

static void resources(){
    World w;
    int x=w.define(F32), tag=w.define(TAG);
    assert(w.define_resource(TAG)==-1 && w.define_resource(KINDS)==-1);
    int sum=w.define_resource(F32), count=w.define_resource(I64), corner=w.define_resource(V2);
    assert(sum==0 && count==1 && corner==2 && w.resource_kind(sum)==F32 && w.resource_kind(3)==-1 && !w.resource(3));
    float zero;
    std::memcpy(&zero,w.resource(sum),4);
    assert(zero==0.0f);
    for(int i=0;i<10;++i) {
        Id id=w.spawn(bit(x)|(i%2 ? bit(tag) : 0)); // Two tables.
        float v=float(i);
        w.put(id,x,&v);
    }
    const int k=Registry::get().find("test_total");
    assert(k>=0 && Registry::get().at(k)->resource_count==1 && Registry::get().at(k)->resources[0].write);
    int fields[]={x};
    int wrong[]={count}, missing[]={9}, ok[]={sum};
    assert(!run_native(w,k,fields,1,0,0,0,Params{}));
    assert(!run_native(w,k,fields,1,0,0,0,Params{},Grids{},wrong,1) && !run_native(w,k,fields,1,0,0,0,Params{},Grids{},missing,1));
    assert(run_native(w,k,fields,1,0,0,0,Params{},Grids{},ok,1) && run_native(w,k,fields,1,0,0,0,Params{},Grids{},ok,1));
    float got;
    std::memcpy(&got,w.resource(sum),4);
    assert(got==90.0f); // 45 per run, accumulated across tables and runs.
    // 64 resources at most.
    for(int i=3;i<MAX_RESOURCES;++i) assert(w.define_resource(I32)==i);
    assert(w.define_resource(I32)==-1);

    // Bounce keeps positions in the box and turns velocities inward.
    World b;
    int p=b.define(V2), v=b.define(V2);
    int lo=b.define_resource(V2), hi=b.define_resource(V2);
    const Vec2 low{0,0}, high{10,5};
    std::memcpy(b.resource(lo),&low,8);
    std::memcpy(b.resource(hi),&high,8);
    const Vec2 starts[][2]={{{-2,3},{-1,1}},{{12,6},{1,1}},{{5,2},{1,-1}},{{-30,-30},{-1,-1}}};
    std::vector<Id> ids;
    for(auto &s : starts) {
        Id id=b.spawn(bit(p)|bit(v));
        b.put(id,p,&s[0]); b.put(id,v,&s[1]);
        ids.push_back(id);
    }
    int pv[]={p,v}, box[]={lo,hi}, backwards[]={hi,hi};
    const int bounce_id=Registry::get().find("bounce_vec2");
    assert(!run_native(b,bounce_id,pv,2,0,0,0,Params{},Grids{},backwards,2));
    assert(run_native(b,bounce_id,pv,2,0,0,0,Params{},Grids{},box,2));
    const Vec2 want[][2]={{{2,3},{1,1}},{{8,4},{-1,-1}},{{5,2},{1,-1}},{{0,0},{1,1}}};
    for(size_t i=0;i<ids.size();++i) {
        Vec2 got_p{}, got_v{};
        Mask m=b.mask(ids[i]);
        b.visit(m,0,bit(p)|bit(v),[&](const Block &blk){
            for(size_t r=0;r<blk.count;++r) if(static_cast<const Id*>(blk.ids)[r]==ids[i]) {
                std::memcpy(&got_p,blk.col[p]+r*8,8);
                std::memcpy(&got_v,blk.col[v]+r*8,8);
            }
        });
        assert(got_p.x==want[i][0].x && got_p.y==want[i][0].y && got_v.x==want[i][1].x && got_v.y==want[i][1].y);
    }

    // Grid plus resources in one kernel.
    World c;
    int cp=c.define(V2), cn=c.define(I32);
    int radius=c.define_resource(F32), hits=c.define_resource(I64);
    const float r=1.5f;
    std::memcpy(c.resource(radius),&r,4);
    for(int i=0;i<5;++i) {
        Id id=c.spawn(bit(cp)|bit(cn));
        Vec2 at{float(i),0};
        c.put(id,cp,&at);
    }
    Grid g;
    assert(g.configure(c,cp,-1,0,0,1.0f) && g.build(c)==5);
    const Grid *bound[]={&g};
    int cf[]={cn,cp}, cr[]={radius,hits};
    assert(run_native(c,Registry::get().find("test_crowd"),cf,2,0,0,0,Params{},Grids{bound,1},cr,2));
    int64_t total_hits;
    std::memcpy(&total_hits,c.resource(hits),8);
    assert(total_hits==8); // Ends see one neighbour, the middle three see two.
}

static void culling(){
    World w;
    int p=w.define(V2), p3=w.define(V3);
    const Vec2 points[]={{0,0},{5,0},{-5,0},{0,9},{2,2}};
    for(auto &at : points) {
        Id id=w.spawn(bit(p));
        w.put(id,p,&at);
    }
    std::vector<float> out(5*8,-1.0f);
    // Keep 0 <= x <= 4 and y <= 3: (0,0) and (2,2), in row order, packed first.
    const float planes[]={-1,0,0,0, 1,0,0,4, 0,1,0,3};
    size_t kept=99;
    assert(w.transforms(p,0,0,out.data(),out.size(),-1,-1,-1,1.0f,planes,3,0.0f,&kept) && kept==2);
    assert(out[3]==0 && out[7]==0 && out[11]==2 && out[15]==2 && out[16]==-1.0f);
    // The margin admits (5,0), and a far plane with no rows inside keeps none.
    assert(w.transforms(p,0,0,out.data(),out.size(),-1,-1,-1,1.0f,planes,3,1.0f,&kept) && kept==3);
    const float none[]={0,0,1,-1}; // z <= -1, never true in 2D.
    assert(w.transforms(p,0,0,out.data(),out.size(),-1,-1,-1,1.0f,none,1,0.0f,&kept) && kept==0);
    assert(w.transforms(p,0,0,out.data(),out.size(),-1,-1,-1,1.0f,nullptr,0,0.0f,&kept) && kept==5);
    assert(!w.transforms(p,0,0,out.data(),out.size(),-1,-1,-1,1.0f,nullptr,2,0.0f,&kept));
    assert(!w.transforms(p,0,0,out.data(),out.size(),-1,-1,-1,1.0f,planes,3,std::nanf(""),&kept));
    // 3D: one plane through the origin facing +Z keeps z <= 0.
    for(float z : {-1.0f,0.0f,1.0f}) {
        Id id=w.spawn(bit(p3));
        Vec3 at{0,0,z};
        w.put(id,p3,&at);
    }
    std::vector<float> out3(3*12);
    const float front[]={0,0,1,0};
    assert(w.transforms(p3,0,0,out3.data(),out3.size(),-1,-1,-1,1.0f,front,1,0.0f,&kept) && kept==2);
    assert(out3[11]==-1.0f && out3[23]==0.0f);
}

// Reads one value of field f from a live entity.
template<class T> static T value(const World &w, Id id, int f){
    T v{};
    bool ok=w.get(id,f,&v);
    assert(ok);
    (void)ok;
    return v;
}
static bool live(const World &w, Id id){ return w.mask(id)>=0; }
static std::vector<Id> ids_of(World &w, Mask m){
    std::vector<Id> out;
    w.visit(m,0,0,[&](const Block &b){
        for(size_t r=0;r<b.count;++r) out.push_back(static_cast<const Id*>(b.ids)[r]);
    });
    return out;
}

static void commands(){
    World w;
    int hp=w.define(F32), pos=w.define(V2), marked=w.define(TAG), kind=w.define(I32);
    CommandState cs;
    Prefab copy;
    copy.mask=bit(hp)|bit(pos)|bit(kind);
    std::array<Bytes,16> seven{};
    const int32_t k7=7;
    std::memcpy(seven.data(),&k7,4);
    copy.values.emplace_back(kind,seven);
    cs.prefabs.push_back(copy);
    Channel ch;
    ch.fields=2; ch.kinds[0]=V2; ch.kinds[1]=I64;
    cs.channels.push_back(std::move(ch));
    Slot spawn_slot; spawn_slot.kind=SPAWN_SLOT; spawn_slot.target=0; spawn_slot.count=1; spawn_slot.fields[0]=pos;
    Slot event_slot; event_slot.kind=EVENT_SLOT; event_slot.target=0;
    Slot tag_slot; tag_slot.kind=TAG_SLOT; tag_slot.target=marked;
    Slot field_slot; field_slot.kind=FIELD_SLOT; field_slot.target=hp;
    Slot wrong_field=field_slot; wrong_field.target=kind;
    for(const Slot &s : {spawn_slot,event_slot,tag_slot,field_slot,spawn_slot,event_slot,tag_slot,wrong_field})
        cs.slots.push_back(s);
    const float hps[]={1,-1,5,1};
    std::vector<Id> ids;
    for(int i=0;i<4;++i){
        Id id=w.spawn(bit(hp)|bit(pos));
        const Vec2 at{float(i),float(2*i)};
        w.put(id,hp,&hps[i]); w.put(id,pos,&at);
        ids.push_back(id);
    }
    const int k=Registry::get().find("test_commands");
    assert(k>=0 && Registry::get().at(k)->command_count==4 && Registry::get().at(k)->takes_commands);
    int f[]={hp,pos};
    // Binding: needs state, four slots, and slots of the right kinds.
    assert(!run_native(w,k,f,2,0,0,0,Params{}));
    assert(!run_native(w,k,f,2,0,0,0,Params{},Grids{},nullptr,0,&cs,0,3));
    assert(!run_native(w,k,f,2,0,0,0,Params{},Grids{},nullptr,0,&cs,1,4));
    assert(!run_native(w,k,f,2,0,0,0,Params{},Grids{},nullptr,0,&cs,4,4)); // Field slot on an I32.
    assert(!run_native(w,k,f,2,0,0,0,Params{},Grids{},nullptr,0,&cs,6,4)); // Past the end.
    assert(run_native(w,k,f,2,0,0,0,Params{},Grids{},nullptr,0,&cs,0,4));
    // Nothing changes before apply.
    assert(live(w,ids[1]) && w.count(0,0)==4 && cs.spawns()==2 && cs.records()==2+2+2+2+3);
    cs.apply(w);
    assert(!live(w,ids[1]) && w.count(0,0)==5);
    assert(value<float>(w,ids[0],hp)==11.0f && value<float>(w,ids[3],hp)==11.0f && value<float>(w,ids[2],hp)==5.0f);
    assert((w.mask(ids[0]) & bit(marked)) && (w.mask(ids[3]) & bit(marked)) && !(w.mask(ids[2]) & bit(marked)));
    auto born=ids_of(w,bit(kind));
    assert(born.size()==2);
    assert(value<int32_t>(w,born[0],kind)==7 && value<float>(w,born[0],hp)==0.0f);
    const Vec2 p0=value<Vec2>(w,born[0],pos), p1=value<Vec2>(w,born[1],pos);
    assert(p0.x==0 && p0.y==0 && p1.x==3 && p1.y==6); // Spawned in record order.
    // Events: readable after apply, in emission order, until the next apply.
    const Channel &c=cs.channels[0];
    assert(c.ready_rows==2 && c.pending_rows==0);
    Vec2 e[2]; int64_t who[2];
    std::memcpy(e,c.ready[0].data(),16);
    std::memcpy(who,c.ready[1].data(),16);
    assert(e[1].x==3 && who[0]==ids[0] && who[1]==ids[3]);
    cs.apply(w);
    assert(cs.channels[0].ready_rows==0);

    // Order: commands replay as recorded; set then add differs from add then set.
    Commands<Field<float>> direct(&cs,3);
    direct.set<0>(ids[2],5.0f); direct.add<0>(ids[2],10.0f);
    direct.add<0>(ids[0],10.0f); direct.set<0>(ids[0],5.0f);
    direct.add<0>(ids[1],1.0f); // Dead: skipped.
    cs.apply(w);
    assert(value<float>(w,ids[2],hp)==15.0f && value<float>(w,ids[0],hp)==5.0f);
    // Untag, and integer addition wraps.
    Commands<Tag> tags(&cs,2);
    tags.untag<0>(ids[0]); tags.untag<0>(ids[2]);
    cs.slots.push_back(Slot{FIELD_SLOT,kind,0,{}});
    Commands<Field<int32_t>> ints(&cs,int(cs.slots.size())-1);
    ints.add<0>(born[0],int32_t(2147483647));
    cs.apply(w);
    assert(!(w.mask(ids[0]) & bit(marked)) && value<int32_t>(w,born[0],kind)==int32_t(0x80000006u));

    // The per-step limit drops records past it and flags the step; discard forgets it all.
    cs.limit=3;
    Commands<Event<Vec2,int64_t>> ev(&cs,1);
    for(int i=0;i<5;++i) ev.emit<0>(Vec2{1,1},int64_t(i));
    assert(cs.overflowed() && cs.records()==3 && cs.channels[0].pending_rows==3);
    cs.discard();
    assert(!cs.overflowed() && cs.records()==0 && cs.channels[0].pending_rows==0);
    cs.limit=1000000;

    // Battle kernels: fire, expire, hit, die.
    World b;
    int cd=b.define(F32), bp=b.define(V2), bv=b.define(V2), life=b.define(F32), dmg=b.define(F32),
        team=b.define(I32), health=b.define(F32), shot=b.define(TAG);
    CommandState bs;
    Prefab bullet;
    bullet.mask=bit(bp)|bit(bv)|bit(life)|bit(dmg)|bit(team)|bit(shot);
    std::array<Bytes,16> v{};
    const float two=2.0f, ten=10.0f;
    std::memcpy(v.data(),&two,4); bullet.values.emplace_back(life,v);
    std::memcpy(v.data(),&ten,4); bullet.values.emplace_back(dmg,v);
    bs.prefabs.push_back(bullet);
    Slot fire_slot; fire_slot.kind=SPAWN_SLOT; fire_slot.target=0; fire_slot.count=2; fire_slot.fields[0]=bp; fire_slot.fields[1]=bv;
    Slot hp_slot; hp_slot.kind=FIELD_SLOT; hp_slot.target=health;
    Channel hits; hits.fields=1; hits.kinds[0]=V2;
    Channel deaths=hits;
    bs.channels.push_back(hits); bs.channels.push_back(deaths);
    Slot hit_event; hit_event.kind=EVENT_SLOT; hit_event.target=0;
    Slot death_event; death_event.kind=EVENT_SLOT; death_event.target=1;
    for(const Slot &s : {fire_slot,hp_slot,hit_event,death_event}) bs.slots.push_back(s);
    // Ship A at the origin moving +x at speed 2, fires; ship B at rest does not.
    // Ship C, team 1, stands 0.5 ahead of the muzzle with 15 health.
    const Mask ship=bit(cd)|bit(bp)|bit(bv)|bit(team)|bit(health);
    Id a=b.spawn(ship), still=b.spawn(ship), enemy=b.spawn(ship);
    const Vec2 a_v{2,0}, zero{0,0}, enemy_p{0.5f,0};
    const int32_t blue=0, red=1;
    const float full=15.0f;
    b.put(a,bv,&a_v); b.put(enemy,bp,&enemy_p); b.put(enemy,team,&red); b.put(enemy,health,&full);
    b.put(a,team,&blue); b.put(still,team,&blue); b.put(still,bv,&zero); b.put(a,health,&full); b.put(still,health,&full);
    const int fire_k=Registry::get().find("fire_vec2");
    int ff[]={cd,bp,bv};
    float fire_p[]={0.5f,8.0f};
    assert(run_native(b,fire_k,ff,3,0,bit(shot),0.1f,Params{fire_p,2},Grids{},nullptr,0,&bs,0,1));
    assert(bs.spawns()==1);
    bs.apply(b);
    auto shots=ids_of(b,bit(shot));
    assert(shots.size()==1);
    const Vec2 sv=value<Vec2>(b,shots[0],bv);
    assert(sv.x==8.0f && sv.y==0.0f && value<float>(b,shots[0],life)==2.0f && value<int32_t>(b,shots[0],team)==0);
    assert(value<float>(b,a,cd)==(0.0f-0.1f)+0.5f && value<float>(b,still,cd)==0.0f);
    // Hit: the shot is within 1.0 of the enemy and of its own ships; only the enemy counts.
    Grid targets;
    assert(targets.configure(b,bp,team,bit(health),0,1.0f) && targets.build(b)==3);
    const Grid *tg[]={&targets};
    const int hit_k=Registry::get().find("hit_vec2");
    int hf[]={bp,dmg,team};
    float radius[]={1.0f};
    assert(!run_native(b,hit_k,hf,3,0,0,0,Params{radius,1},Grids{tg,1},nullptr,0,&bs,1,1));
    assert(run_native(b,hit_k,hf,3,0,0,0,Params{radius,1},Grids{tg,1},nullptr,0,&bs,1,2));
    bs.apply(b);
    assert(!live(b,shots[0]) && value<float>(b,enemy,health)==5.0f && value<float>(b,a,health)==15.0f);
    assert(bs.channels[0].ready_rows==1);
    // Two more hits in one step stack before death is checked in the next.
    for(int i=0;i<2;++i){
        Id s=b.spawn(bullet.mask);
        b.put(s,bp,&zero); b.put(s,dmg,&ten);
    }
    assert(targets.build(b)==3);
    assert(run_native(b,hit_k,hf,3,0,0,0,Params{radius,1},Grids{tg,1},nullptr,0,&bs,1,2));
    bs.apply(b);
    assert(value<float>(b,enemy,health)==-15.0f && bs.channels[0].ready_rows==2 && ids_of(b,bit(shot)).empty());
    const int die_k=Registry::get().find("die_vec2");
    int df[]={health,bp};
    assert(run_native(b,die_k,df,2,0,0,0,Params{},Grids{},nullptr,0,&bs,3,1));
    bs.apply(b);
    assert(!live(b,enemy) && live(b,a) && bs.channels[1].ready_rows==1 && bs.channels[0].ready_rows==0);
    // Expire: counts down and destroys at zero.
    Id s=b.spawn(bullet.mask);
    float half=0.25f;
    b.put(s,life,&half);
    const int exp_k=Registry::get().find("expire");
    int ef[]={life};
    assert(run_native(b,exp_k,ef,1,0,0,0.2f,Params{},Grids{},nullptr,0,&bs,0,0));
    bs.apply(b);
    assert(live(b,s));
    assert(run_native(b,exp_k,ef,1,0,0,0.2f,Params{},Grids{},nullptr,0,&bs,0,0));
    bs.apply(b);
    assert(!live(b,s));
}

// Bounded nearest selection (E2) against the reference: every eligible entry,
// fully sorted, then truncated. Ordered ids must match exactly.
static void nearest(){
    std::mt19937 rng(11);
    for(int dim : {2,3}) {
        World w;
        int p=w.define(dim==2 ? V2 : V3), team=w.define(I32);
        std::vector<Id> ids;
        auto add=[&](float x,float y,float z,int32_t k){
            Id id=w.spawn(bit(p)|bit(team));
            const float v[3]={x,y,z};
            w.put(id,p,v); w.put(id,team,&k);
            ids.push_back(id);
            return id;
        };
        std::uniform_real_distribution<float> spread(-80.0f,80.0f);
        for(int i=0;i<2500;++i) add(spread(rng),spread(rng),spread(rng),i%3);
        // Ties: a ring of points at equal distance from the origin, and coincident points.
        for(int i=0;i<24;++i) add(i%2 ? 5.0f : -5.0f, 0.0f, 0.0f, i%3);
        for(int i=0;i<24;++i) add(0.0f, i%2 ? 5.0f : -5.0f, 0.0f, i%3);
        for(int i=0;i<60;++i) add(-3.25f,-3.25f,-3.25f,i%2); // A dense cluster at negative coordinates.
        Grid g;
        assert(g.configure(w,p,team,0,0,4.0f) && g.build(w)>0);
        // Some entities die after the build: the query must drop them.
        for(size_t i=0;i<ids.size();i+=17) w.erase(ids[i]);
        auto reference=[&](const float *q,float r,int mode,int32_t key,uint64_t limit){
            std::vector<Neighbor> all;
            g.near(q,r,[&](const Neighbor &n){
                if((mode==1 && n.key!=key) || (mode==2 && n.key==key) || w.mask(n.id)<0) return;
                all.push_back(n);
            });
            std::sort(all.begin(),all.end(),nearer);
            if(limit && all.size()>limit) all.resize(size_t(limit));
            std::vector<Id> out;
            for(auto &n : all) out.push_back(n.id);
            return out;
        };
        std::vector<Neighbor> found;
        auto check=[&](const float *q,float r,int mode,int32_t key,uint64_t limit){
            const size_t eligible=query_nearest(g,w,q,r,mode,key,limit,found);
            std::vector<Id> got;
            for(auto &n : found) got.push_back(n.id);
            assert(got==reference(q,r,mode,key,limit));
            assert(found.size()==(limit && limit<eligible ? limit : eligible));
            return eligible;
        };
        const float radii[]={0.0f,1.0f,4.0f,5.0f,12.0f,40.0f,1e30f}; // 5 sits exactly on the ring; 1e30 is the linear fallback.
        for(int trial=0;trial<300;++trial) {
            float q[3]={spread(rng),spread(rng),dim==3 ? spread(rng) : 0.0f};
            if(trial%5==0) {q[0]=0; q[1]=0; q[2]=0;}
            if(trial%7==0) {q[0]=-3.25f; q[1]=-3.25f; q[2]=dim==3 ? -3.25f : 0.0f;}
            const float r=radii[trial%7];
            const int mode=trial%3;
            for(uint64_t limit : {uint64_t(0),uint64_t(1),uint64_t(10)}) {
                const size_t m=check(q,r,mode,1,limit);
                check(q,r,mode,1,m);       // A limit equal to the eligible count.
                check(q,r,mode,1,m+5);     // And above it.
            }
        }
        // Empty matches.
        const float far[3]={1e6f,1e6f,dim==3 ? 1e6f : 0.0f};
        assert(check(far,1.0f,0,0,1)==0 && found.empty());
    }
    std::puts("nearest: bounded selection matches the full sort");
}

// Grid counters (E1): off by default; while on, they add up to what was done.
static void grid_profile(){
    World w;
    int p=w.define(V2);
    for(int i=0;i<100;++i) {
        Id id=w.spawn(bit(p));
        const float v[2]={float(i%10),float(i/10)};
        w.put(id,p,v);
    }
    Grid g;
    GridStats st;
    assert(g.configure(w,p,-1,0,0,1.0f));
    g.build(w);
    int calls=0;
    g.near(Vec2{5,5},1.5f,[&](const Neighbor&){++calls;});
    assert(st.queries==0 && st.builds==0);
    g.profile(&st);
    g.build(w);
    int matched=0;
    g.near(Vec2{5,5},1.5f,[&](const Neighbor&){++matched;});
    assert(matched==calls && st.builds==1 && st.built==100 && st.queries==1 && st.linear==0 &&
           st.matches==matched && st.examined>=matched);
    // A radius wider than the table falls back to one pass over every entry.
    g.near(Vec2{5,5},1e6f,[&](const Neighbor&){});
    assert(st.queries==2 && st.linear==1 && st.matches==matched+100 && st.examined>=100+matched);
    g.profile(nullptr);
    g.near(Vec2{5,5},1.5f,[&](const Neighbor&){});
    assert(st.queries==2);
}

// A shooting range: ship classes in separate grids, keyed by team.
struct Range {
    World w;
    int pos, vel, damage, team, hp, armor;
    std::vector<Grid> grids;
    CommandState cs;
    Range() {
        pos=w.define(V3); vel=w.define(V3); damage=w.define(F32); team=w.define(I32);
        hp=w.define(F32); armor=w.define(F32);
        Channel hits;
        hits.fields=1; hits.kinds[0]=V3;
        cs.channels.push_back(hits);
    }
    Id ship(int cls, Vec3 at, int32_t side, Vec3 v = Vec3{0,0,0}) {
        (void)cls;
        Id id=w.spawn(bit(pos)|bit(vel)|bit(team)|bit(hp)|bit(armor)|bit(12+cls));
        const float full=100.0f, plate=50.0f;
        w.put(id,pos,&at); w.put(id,vel,&v); w.put(id,team,&side); w.put(id,hp,&full); w.put(id,armor,&plate);
        return id;
    }
    Id shot(Vec3 at, Vec3 v, float dmg, int32_t side) {
        Id id=w.spawn(bit(pos)|bit(vel)|bit(damage)|bit(team));
        w.put(id,pos,&at); w.put(id,vel,&v); w.put(id,damage,&dmg); w.put(id,team,&side);
        return id;
    }
    void classes(int n) {
        while(w.define(TAG)<12+n-1) {}
        grids.resize(size_t(n));
        for(int c=0;c<n;++c) {
            assert(grids[c].configure(w,pos,team,bit(12+c),0,8.0f));
        }
        // One Field slot per class, then the event.
        for(int c=0;c<n;++c) { Slot s; s.kind=FIELD_SLOT; s.target=hp; cs.slots.push_back(s); }
        Slot e; e.kind=EVENT_SLOT; e.target=0; cs.slots.push_back(e);
    }
    void build() { for(auto &g : grids) g.build(w); }
    float health(Id id) { float v=0; w.get(id,hp,&v); return v; }
    float plating(Id id) { float v=0; w.get(id,armor,&v); return v; }
    bool impact(std::vector<float> params) {
        const int n=int(grids.size());
        const Grid *bound[4];
        for(int c=0;c<n;++c) bound[c]=&grids[c];
        int fields[]={pos,damage,team};
        char name[32];
        std::snprintf(name,sizeof name,"impact%d_vec3",n);
        return run_native(w,Registry::get().find(name),fields,3,0,bit(hp),0.0f,Params{params.data(),params.size()},
                          Grids{bound,n},nullptr,0,&cs,0,n+1);
    }
    bool sweep(std::vector<float> params, float dt) {
        const int n=int(grids.size());
        const Grid *bound[4];
        for(int c=0;c<n;++c) bound[c]=&grids[c];
        int fields[]={pos,vel,damage,team};
        int look[]={vel};
        char name[32];
        std::snprintf(name,sizeof name,"sweep%d_vec3",n);
        return run_native(w,Registry::get().find(name),fields,4,0,bit(hp),dt,Params{params.data(),params.size()},
                          Grids{bound,n},nullptr,0,&cs,0,n+1,nullptr,look,1);
    }
    std::vector<Vec3> events() {
        const Channel &c=cs.channels[0];
        std::vector<Vec3> out(c.ready_rows);
        if(c.ready_rows) std::memcpy(out.data(),c.ready[0].data(),c.ready_rows*12);
        return out;
    }
};

// Exclusive impacts (E4): one hit per projectile across every class.
static void impacts(){
    {
        // Overlapping classes: a fighter and a destroyer both within reach.
        Range r;
        r.classes(2);
        Id fighter=r.ship(0,Vec3{2,0,0},1), destroyer=r.ship(1,Vec3{0,3,0},1);
        Id bolt=r.shot(Vec3{0,0,0},Vec3{0,0,0},10.0f,0);
        r.build();
        // Policy 0: nearest center; radii 4 for fighters, 6 for destroyers.
        assert(r.impact({0.0f,4.0f,6.0f}));
        r.cs.apply(r.w);
        assert(r.health(fighter)==90.0f && r.health(destroyer)==100.0f && !live(r.w,bolt) && r.events().size()==1);
        // Policy 1: deepest relative to the class radius: 4/16 for the fighter, 9/144 for the destroyer.
        Id bolt2=r.shot(Vec3{0,0,0},Vec3{0,0,0},10.0f,0);
        r.build();
        assert(r.impact({1.0f,4.0f,12.0f}));
        r.cs.apply(r.w);
        assert(r.health(fighter)==90.0f && r.health(destroyer)==90.0f && !live(r.w,bolt2));
    }
    {
        // Duplicate membership and equal distances: lower token, then earlier class.
        Range r;
        r.classes(2);
        Id a=r.ship(0,Vec3{1,0,0},1), b=r.ship(0,Vec3{-1,0,0},1);
        r.build();
        // Put a in the second grid as well, by tagging it.
        r.w.change(a,r.w.mask(a)|bit(13));
        r.build();
        r.shot(Vec3{0,0,0},Vec3{0,0,0},5.0f,0);
        assert(r.impact({0.0f,4.0f,4.0f}));
        r.cs.apply(r.w);
        const Id low=a<b ? a : b, high=a<b ? b : a;
        assert(r.health(low)==95.0f && r.health(high)==100.0f && r.events().size()==1);
    }
    {
        // Friendly-only shots hit nothing and survive; several shots on one ship add up.
        Range r;
        r.classes(1);
        Id ship=r.ship(0,Vec3{0,0,0},1);
        Id friendly=r.shot(Vec3{0,0,0},Vec3{0,0,0},10.0f,1);
        r.shot(Vec3{0.5f,0,0},Vec3{0,0,0},10.0f,0);
        r.shot(Vec3{-0.5f,0,0},Vec3{0,0,0},7.0f,0);
        r.build();
        assert(r.impact({0.0f,2.0f}));
        r.cs.apply(r.w);
        assert(live(r.w,friendly) && r.health(ship)==83.0f && r.events().size()==2);
    }
    {
        // Light armor routing: each class's Field slot names its own column.
        Range r;
        r.classes(2);
        r.cs.slots[1].target=r.armor; // Destroyers lose armor, fighters health.
        Id destroyer=r.ship(1,Vec3{0,0,0},1);
        r.shot(Vec3{1,0,0},Vec3{0,0,0},10.0f,0);
        r.build();
        assert(r.impact({0.0f,4.0f,4.0f}));
        r.cs.apply(r.w);
        assert(r.health(destroyer)==100.0f && r.plating(destroyer)==40.0f);
    }
    {
        // A projectile that also expires this step still lands its hit once.
        Range r;
        r.classes(1);
        int life=r.w.define(F32);
        Id ship=r.ship(0,Vec3{0,0,0},1);
        Id bolt=r.shot(Vec3{1,0,0},Vec3{0,0,0},10.0f,0);
        r.w.change(bolt,r.w.mask(bolt)|bit(life));
        const float little=0.01f;
        r.w.put(bolt,life,&little);
        r.build();
        assert(r.impact({0.0f,4.0f}));
        int lf[]={life};
        assert(run_native(r.w,Registry::get().find("expire"),lf,1,0,0,0.1f,Params{},Grids{},nullptr,0,&r.cs,0,0));
        r.cs.apply(r.w);
        assert(r.health(ship)==90.0f && !live(r.w,bolt) && r.events().size()==1);
    }
    {
        // Command budget exhaustion stays visible.
        Range r;
        r.classes(1);
        r.ship(0,Vec3{0,0,0},1);
        for(int i=0;i<10;++i) r.shot(Vec3{0.1f*float(i),0,0},Vec3{0,0,0},1.0f,0);
        r.build();
        r.cs.limit=5;
        assert(r.impact({0.0f,4.0f}) && r.cs.overflowed());
        r.cs.discard();
    }
    std::puts("impacts: one hit per projectile across classes");
}

// Swept collision (E8): contacts between samples, earliest first.
static void sweeps(){
    auto one=[](Vec3 shot_at,Vec3 shot_v,Vec3 ship_at,Vec3 ship_v,float radius,float vmax,float dt){
        Range r;
        r.classes(1);
        Id ship=r.ship(0,ship_at,1,ship_v);
        Id bolt=r.shot(shot_at,shot_v,10.0f,0);
        r.build();
        assert(r.sweep({vmax,radius},dt));
        r.cs.apply(r.w);
        auto ev=r.events();
        return std::make_tuple(r.health(ship)<100.0f,!live(r.w,bolt),ev);
    };
    // 15 m in one step through a 12 m diameter target, both endpoints outside it.
    auto [hit,gone,ev]=one(Vec3{-7.5f,0,0},Vec3{150,0,0},Vec3{0,0,0},Vec3{0,0,0},6.0f,0.0f,0.1f);
    assert(hit && gone && ev.size()==1 && std::fabs(ev[0].x+6.0f)<1e-4f);
    // The same path missed by an endpoint-only check.
    {
        Range r;
        r.classes(1);
        Id ship=r.ship(0,Vec3{0,0,0},1);
        r.shot(Vec3{-7.5f,0,0},Vec3{150,0,0},10.0f,0);
        r.build();
        assert(r.impact({0.0f,6.0f}));
        r.cs.apply(r.w);
        assert(r.health(ship)==100.0f);
    }
    // A moving target: it crosses the path during the step.
    auto [hit2,gone2,ev2]=one(Vec3{-20,0,0},Vec3{200,0,0},Vec3{0,-30,0},Vec3{0,300,0},2.0f,300.0f,0.1f);
    assert(hit2 && gone2 && ev2.size()==1);
    // The same target at rest is missed.
    auto [hit3,gone3,ev3]=one(Vec3{-20,0,0},Vec3{200,0,0},Vec3{0,-30,0},Vec3{0,0,0},2.0f,300.0f,0.1f);
    assert(!hit3 && !gone3 && ev3.empty());
    // A near miss passes 6.01 from the center of a radius 6 target.
    auto [hit4,gone4,ev4]=one(Vec3{-7.5f,6.01f,0},Vec3{150,0,0},Vec3{0,0,0},Vec3{0,0,0},6.0f,0.0f,0.1f);
    assert(!hit4 && !gone4);
    // Initial overlap and zero relative velocity: contact at time 0.
    auto [hit5,gone5,ev5]=one(Vec3{1,0,0},Vec3{50,0,0},Vec3{0,0,0},Vec3{50,0,0},2.0f,50.0f,0.1f);
    assert(hit5 && gone5 && ev5.size()==1 && ev5[0].x==1.0f);
    // Zero relative velocity apart: no contact.
    auto [hit6,gone6,ev6]=one(Vec3{5,0,0},Vec3{50,0,0},Vec3{0,0,0},Vec3{50,0,0},2.0f,50.0f,0.1f);
    assert(!hit6 && !gone6);
    {
        // Two contacts on one path: the earlier one wins, wherever its grid is.
        Range r;
        r.classes(2);
        Id near_ship=r.ship(1,Vec3{-2,0,0},1), far_ship=r.ship(0,Vec3{4,0,0},1);
        r.shot(Vec3{-10,0,0},Vec3{200,0,0},10.0f,0);
        r.build();
        assert(r.sweep({0.0f,1.0f,1.0f},0.1f));
        r.cs.apply(r.w);
        assert(r.health(near_ship)==90.0f && r.health(far_ship)==100.0f);
    }
    std::puts("sweeps: continuous contacts");
}

// Cross-entity reads (E7): Lookup and the gather kernels.
static void lookups(){
    World w;
    int p=w.define(V3), target=w.define(I64), out=w.define(V3), ok=w.define(I32), other=w.define(TAG);
    Id a=w.spawn(bit(p)), b=w.spawn(bit(p)|bit(other)), bare=w.spawn(bit(other));
    const Vec3 pa{1,2,3}, pb{4,5,6};
    w.put(a,p,&pa); w.put(b,p,&pb);
    Id dead=w.spawn(bit(p));
    w.erase(dead);
    const Id refs[]={b,a,dead,bare,0,a};
    std::vector<Id> seekers;
    for(Id ref : refs) {
        Id s=w.spawn(bit(target)|bit(out)|bit(ok));
        w.put(s,target,&ref);
        seekers.push_back(s);
    }
    // Bulk gather in requester order.
    Vec3 values[6];
    int32_t valid[6];
    assert(w.gather(refs,6,p,values,valid)==3);
    assert(valid[0]==1 && values[0].x==4 && valid[1]==1 && values[1].z==3 && !valid[2] && !valid[3] && !valid[4] &&
           valid[5]==1 && values[2].x==0 && values[3].y==0);
    assert(w.gather(refs,6,other,values,valid)==-1);
    // The native gather kernel.
    int f[]={target,out,ok}, look[]={p};
    const int k=Registry::get().find("gather_vec3");
    assert(run_native(w,k,f,3,0,0,0.0f,Params{},Grids{},nullptr,0,nullptr,0,0,nullptr,look,1));
    for(size_t i=0;i<seekers.size();++i) {
        Vec3 v{}; int32_t flag=-1;
        w.get(seekers[i],out,&v); w.get(seekers[i],ok,&flag);
        assert(flag==valid[i] && v.x==values[i].x && v.y==values[i].y && v.z==values[i].z);
    }
    // A kernel cannot look up a column it writes, and kinds and counts must match.
    int self[]={out};
    assert(!run_native(w,k,f,3,0,0,0.0f,Params{},Grids{},nullptr,0,nullptr,0,0,nullptr,self,1));
    assert(!run_native(w,k,f,3,0,0,0.0f,Params{},Grids{},nullptr,0,nullptr,0,0,nullptr,f,1));
    assert(!run_native(w,k,f,3,0,0,0.0f,Params{},Grids{},nullptr,0,nullptr,0,0));
    std::puts("lookups: gathers by token in requester order");
}

// Roll in the transform generator (E5).
static void rolled(){
    World w;
    int p=w.define(V3), d=w.define(V3), roll=w.define(F32), s=w.define(F32), flat=w.define(V2);
    auto make=[&](Vec3 dir,float r){
        Id id=w.spawn(bit(p)|bit(d)|bit(roll)|bit(s));
        const Vec3 at{1,2,3};
        const float k=2.0f;
        w.put(id,p,&at); w.put(id,d,&dir); w.put(id,roll,&r); w.put(id,s,&k);
        return id;
    };
    make(Vec3{0,0,-1},0.0f);
    float plain[12], zero[12];
    assert(w.transforms(p,0,0,plain,12,-1,d,s) && w.transforms(p,0,0,zero,12,-1,d,s,1.0f,nullptr,0,0.0f,nullptr,roll));
    // Zero roll gives the same values (a zero may change sign; omitting roll is the bit-exact path).
    for(int i=0;i<12;++i) assert(plain[i]==zero[i]);
    auto row=[&](Vec3 dir,float r,float *o){
        World one;
        int pp=one.define(V3), dd=one.define(V3), rr=one.define(F32);
        Id id=one.spawn(bit(pp)|bit(dd)|bit(rr));
        const Vec3 at{0,0,0};
        one.put(id,pp,&at); one.put(id,dd,&dir); one.put(id,rr,&r);
        assert(one.transforms(pp,0,0,o,12,-1,dd,-1,1.0f,nullptr,0,0.0f,nullptr,rr));
    };
    float o[12];
    // Facing -Z (identity basis), a quarter turn: x' = y, y' = -x.
    row(Vec3{0,0,-1},1.5707963267948966f,o);
    auto near0=[](float a,float b){ return std::fabs(a-b)<1e-6f; };
    // Row-major 3x4: column x is (o[0], o[4], o[8]), y is (o[1], o[5], o[9]).
    assert(near0(o[0],0) && near0(o[4],1) && near0(o[8],0) && near0(o[1],-1) && near0(o[5],0) && near0(o[9],0));
    // Near-vertical and degenerate facing stay orthonormal.
    for(Vec3 dir : {Vec3{0,1,0},Vec3{1e-7f,-1,0},Vec3{0,0,0}}) {
        row(dir,0.7f,o);
        const float x[3]={o[0],o[4],o[8]}, y[3]={o[1],o[5],o[9]}, z[3]={o[2],o[6],o[10]};
        auto dotp=[](const float *a,const float *b){ return a[0]*b[0]+a[1]*b[1]+a[2]*b[2]; };
        assert(near0(dotp(x,x),1) && near0(dotp(y,y),1) && near0(dotp(z,z),1) &&
               std::fabs(dotp(x,y))<1e-6f && std::fabs(dotp(x,z))<1e-6f && std::fabs(dotp(y,z))<1e-6f);
    }
    // Roll needs 3D, facing and an F32 column.
    Id f2=w.spawn(bit(flat));
    (void)f2;
    float two[8];
    assert(!w.transforms(flat,0,0,two,8,-1,-1,-1,1.0f,nullptr,0,0.0f,nullptr,roll));
    assert(!w.transforms(p,0,0,plain,12,-1,-1,-1,1.0f,nullptr,0,0.0f,nullptr,roll));
    assert(!w.transforms(p,0,0,plain,12,-1,d,-1,1.0f,nullptr,0,0.0f,nullptr,d));
    // Culling to nothing keeps zero rows.
    const float away[4]={1,0,0,-1000};
    size_t kept=7;
    assert(w.transforms(p,0,0,plain,12,-1,d,s,1.0f,away,1,0.0f,&kept,roll) && kept==0);
    std::puts("roll: transforms");
}

// The death event with token, position and velocity.
static void full_deaths(){
    World w;
    int hp=w.define(F32), p=w.define(V2), v=w.define(V2);
    CommandState cs;
    Channel ch;
    ch.fields=3; ch.kinds[0]=I64; ch.kinds[1]=V2; ch.kinds[2]=V2;
    cs.channels.push_back(ch);
    Slot e; e.kind=EVENT_SLOT; e.target=0; cs.slots.push_back(e);
    Id doomed=w.spawn(bit(hp)|bit(p)|bit(v)), fine=w.spawn(bit(hp)|bit(p)|bit(v));
    const float zero=0, full=1;
    const Vec2 at{3,4}, vel{5,6};
    w.put(doomed,hp,&zero); w.put(doomed,p,&at); w.put(doomed,v,&vel); w.put(fine,hp,&full);
    int f[]={hp,p,v};
    assert(run_native(w,Registry::get().find("die_full_vec2"),f,3,0,0,0.0f,Params{},Grids{},nullptr,0,&cs,0,1));
    cs.apply(w);
    const Channel &c=cs.channels[0];
    Id who; Vec2 where, how;
    assert(c.ready_rows==1);
    std::memcpy(&who,c.ready[0].data(),8); std::memcpy(&where,c.ready[1].data(),8); std::memcpy(&how,c.ready[2].data(),8);
    assert(who==doomed && where.x==3 && how.y==6 && !live(w,doomed) && live(w,fine));
}

int main(){
    parity(true); parity(false); churn(); natives(); bulk(); storage(); presentation(); grids(); separation(); resources(); culling();
    commands();
    nearest(); grid_profile(); impacts(); sweeps(); lookups(); rolled(); full_deaths();
    puts("Native PASS: 2 x 600 steps, FMA control, 30000 structural operations, native kernels, bulk operations, transforms, grids, resources, culling, commands, nearest selection, grid counters, impacts, sweeps, lookups, roll, death events");
}
