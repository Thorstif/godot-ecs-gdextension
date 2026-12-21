#include "../gdextension_interface.h"
#include "native.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <limits>
#include <vector>

// Small private ABI. The public, named methods live in ecs_world.gd.
namespace {
using Type = GDExtensionVariantType;
using V = GDExtensionVariantPtr;
using C = GDExtensionConstVariantPtr;
using namespace sim;
#define T(x) GDEXTENSION_VARIANT_TYPE_##x
#define IMPORTS(X) \
 X(classdb_construct_object3,ClassdbConstructObject3) \
 X(classdb_get_method_bind,ClassdbGetMethodBind) \
 X(object_method_bind_ptrcall,ObjectMethodBindPtrcall) \
 X(classdb_register_extension_class6,ClassdbRegisterExtensionClass6) \
 X(classdb_register_extension_class_method,ClassdbRegisterExtensionClassMethod) \
 X(classdb_unregister_extension_class,ClassdbUnregisterExtensionClass) \
 X(object_set_instance,ObjectSetInstance) \
 X(string_name_new_with_utf8_chars,StringNameNewWithUtf8Chars) \
 X(string_new_with_utf8_chars,StringNewWithUtf8Chars) \
 X(string_to_utf8_chars,StringToUtf8Chars) \
 X(print_error,PrintError) \
 X(variant_get_ptr_destructor,VariantGetPtrDestructor) \
 X(get_variant_from_type_constructor,GetVariantFromTypeConstructor) \
 X(get_variant_to_type_constructor,GetVariantToTypeConstructor) \
 X(variant_get_type,VariantGetType) \
 X(variant_destroy,VariantDestroy) \
 X(variant_call,VariantCall) \
 X(variant_get_ptr_internal_getter,GetVariantGetInternalPtrFunc) \
 X(packed_int32_array_operator_index_const,PackedInt32ArrayOperatorIndexConst) \
 X(packed_int64_array_operator_index_const,PackedInt64ArrayOperatorIndexConst) \
 X(packed_float32_array_operator_index_const,PackedFloat32ArrayOperatorIndexConst) \
 X(packed_vector2_array_operator_index_const,PackedVector2ArrayOperatorIndexConst) \
 X(packed_vector3_array_operator_index_const,PackedVector3ArrayOperatorIndexConst) \
 X(packed_int32_array_operator_index,PackedInt32ArrayOperatorIndex) \
 X(packed_int64_array_operator_index,PackedInt64ArrayOperatorIndex) \
 X(packed_float32_array_operator_index,PackedFloat32ArrayOperatorIndex) \
 X(packed_vector2_array_operator_index,PackedVector2ArrayOperatorIndex) \
 X(packed_vector3_array_operator_index,PackedVector3ArrayOperatorIndex)
#define DECLARE(name,type) GDExtensionInterface##type name;
IMPORTS(DECLARE)
GDExtensionClassLibraryPtr library;
struct alignas(16) Storage { unsigned char data[64]; };
struct Name {
    Storage s;
    explicit Name(const char *name){string_name_new_with_utf8_chars(&s,name);}
    ~Name(){variant_get_ptr_destructor(T(STRING_NAME))(&s);}
    operator void*(){return &s;}
};
constexpr Type packed[] = {T(NIL),T(PACKED_INT32_ARRAY),T(PACKED_INT64_ARRAY),
    T(PACKED_FLOAT32_ARRAY),T(PACKED_VECTOR2_ARRAY),T(PACKED_VECTOR3_ARRAY)};
int64_t integer(C p) {
    int64_t x;
    get_variant_to_type_constructor(T(INT))(&x,const_cast<V>(p));
    return x;
}
int64_t length(C v){
    Name size("size");
    Storage result;
    GDExtensionCallError err{};
    variant_call(const_cast<V>(v),size,nullptr,0,&result,&err);
    auto n=err.error==GDEXTENSION_CALL_OK ? integer(&result) : -1;
    variant_destroy(&result);
    return n;
}
void *first(int kind,void *p){
    switch(kind){
        case I32: return packed_int32_array_operator_index(p,0);
        case I64: return packed_int64_array_operator_index(p,0);
        case F32: return packed_float32_array_operator_index(p,0);
        case V2: return packed_vector2_array_operator_index(p,0);
        case V3: return packed_vector3_array_operator_index(p,0);
        default: return nullptr;
    }
}
const void *first_const(int kind,void *p){
    switch(kind){
        case I32: return packed_int32_array_operator_index_const(p,0);
        case I64: return packed_int64_array_operator_index_const(p,0);
        case F32: return packed_float32_array_operator_index_const(p,0);
        case V2: return packed_vector2_array_operator_index_const(p,0);
        case V3: return packed_vector3_array_operator_index_const(p,0);
        default: return nullptr;
    }
}
bool field_index(int64_t i){return i>=0 && i<MAX_FIELDS;}
constexpr int MAX_GRIDS=16;
// Profiling modes (op 51): nothing, counters only, counters and elapsed time.
enum ProfileMode { PROFILE_OFF, PROFILE_COUNTERS, PROFILE_TIMED };
int64_t now_ns(){
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}
// Script-side query counters per grid, next to the grid's own GridStats.
struct ScriptQueries {
    int64_t queries = 0, eligible = 0, returned = 0, build_ns = 0;
};
// What the last native call (op 19) and any script queries since did. Taken
// and reset by op 52. Query time is nested inside the caller's own time.
struct CallStats {
    int64_t rows = 0, elapsed_ns = 0, records = 0, queries = 0, query_ns = 0;
};
// One SimStorage object: the world and the spatial grids defined over it.
struct Instance {
    World world;
    std::vector<Grid> grids;
    std::vector<Neighbor> found; // Script query scratch.
    int64_t visible = 0;         // Rows kept by the last transforms call.
    CommandState commands;       // Deferred kernel commands and event channels.
    int profile = PROFILE_OFF;
    std::array<GridStats,MAX_GRIDS> grid_stats{};       // Fixed addresses: grids point here.
    std::array<ScriptQueries,MAX_GRIDS> script_queries{};
    CallStats call;
    std::vector<int32_t> valid;  // Validity of the last gather, taken by op 56.
    void attach(size_t g){ grids[g].profile(profile ? &grid_stats[g] : nullptr); }
};
// Borrows a packed array argument of one exact type for the duration of a call.
struct Packed {
    Type type;
    Storage s;
    int64_t n=-1;
    bool ok=false;
    Packed(C v,Type t):type(t){
        if(variant_get_type(v)!=t || (n=length(v))<0) return;
        get_variant_to_type_constructor(t)(&s,const_cast<V>(v));
        ok=true;
    }
    ~Packed(){if(ok) variant_get_ptr_destructor(type)(&s);}
    Packed(const Packed&)=delete;
    Packed &operator=(const Packed&)=delete;
};
// The packed array inside an output argument, written in place. The facade passes
// a fresh array that nothing else references, so writing does not trigger a
// copy-on-write duplicate; a shared array would still be copied, safely.
void *inner(C v,int kind){
    return variant_get_ptr_internal_getter(packed[kind])(const_cast<V>(v));
}
// Copies a String argument into buf as UTF-8. False if not a String or too long.
template<size_t N> bool read_name(C v,char (&buf)[N]){
    if(variant_get_type(v)!=T(STRING)) return false;
    Storage text;
    get_variant_to_type_constructor(T(STRING))(&text,const_cast<V>(v));
    auto n=string_to_utf8_chars(&text,buf,N-1);
    variant_get_ptr_destructor(T(STRING))(&text);
    if(n<0 || n>=int64_t(N)) return false;
    buf[n]=0;
    return true;
}
double real(C p){
    double x;
    get_variant_to_type_constructor(T(FLOAT))(&x,const_cast<V>(p));
    return x;
}
// Opcodes: 0 define, 1 spawn, 2 erase, 3 mask, 4 change, 5 count, 6 read, 7 write,
// 8 put, 9 retired, 10 retired, 11 populate, 12 transforms, 13 retired, 14 remaining,
// 15 kernel id by name, 16 term count, 17 term kind|write<<8, 18 param count,
// 19 run kernel, 20 kernel slot count, 21 kernel name, 22 registration problem by name,
// 23 spawn many (mask, n, PackedInt64Array out), 24 put many (field, ids, values),
// 25 erase many (ids), 26 first dead id index (ids), 27 transforms with options
// (required, excluded, pos, prev, facing, scale, alpha FLOAT, PackedFloat32Array out),
// 28 kernel grid count, 29 define grid (pos, key or -1, required, excluded, cell FLOAT),
// 30 build grid, 31 query grid (grid, key mode 0 any / 1 equal / 2 differ, key,
// limit or 0, point VECTOR3, radius FLOAT) returning the hit count, nearest first,
// 32 take query hits (PackedInt64Array sized to the count), 33 define resource (kind),
// 34 get resource (index, packed array of 1), 35 set resource (index, packed array of 1),
// 36 kernel resource count, 37 kernel resource term kind|write<<8,
// 38 rows kept by the last transforms call, 39 kernel command slot count,
// 40 kernel command slot (kind | count<<4 | value kind t << (8+3t)), 41 define prefab
// (mask), 42 prefab value (prefab, field, packed array of 1), 43 define event channel
// (kinds encoded like fields), 44 bind command slot (kind, target, encoded fields),
// 45 apply commands (1 applied, 0 over the limit, -1 short of spawn capacity; both
// failures discard), 46 discard commands, 47 event rows (channel), 48 event column
// (channel, field, packed array sized to the rows), 49 set command limit (records),
// 50 command preflight (script spawns), 51 profiling mode (0 off, 1 counters,
// 2 timed), 52 take call stats (PackedInt64Array of 5), 53 take grid stats (grid,
// PackedInt64Array of 10), 54 transforms with roll (op 27 with roll after scale),
// 55 gather (field, PackedInt64Array refs, packed output), 56 take gather validity
// (PackedInt32Array), 57 run kernel with lookups (op 19 with encoded lookup
// columns after command slots), 58 kernel lookup count, 59 kernel lookup term kind,
// 60 whether a kernel records commands (1 or 0).
// Op 19 binds resources after grids and command slots (base | count<<32) after
// resources; op 27 culls by planes (PackedFloat32Array, 4 floats each) with a
// margin FLOAT before its output buffer.
void dispatch(void*,void *instance,const C *args,GDExtensionInt argc,V out,GDExtensionCallError *error){
    auto &inst=*static_cast<Instance*>(instance);
    auto &world=inst.world;
    *error={};
    auto reply=[&](int64_t v){
        variant_destroy(out);
        get_variant_from_type_constructor(T(INT))(out,&v);
    };
    if(argc<1 || variant_get_type(args[0])!=T(INT)) return reply(-1);
    auto op=integer(args[0]);
    constexpr int counts[]={2,2,2,2,3,3,5,5,4,6,1,3,5,6,1,2,2,3,2,10,1,2,2,4,4,2,2,11,2,6,2,7,2,2,3,3,2,3,1,
                            2,3,2,4,2,4,1,1,2,4,2,2,2,2,3,12,4,2,11,2,3,2};
    // Trailing non-integer arguments: packed arrays, floats, a Vector3 or a String.
    constexpr int tails[]={0,0,0,0,0,0,1,1,1,1,0,0,1,1,0,1,0,0,0,2,0,0,1,1,2,1,1,4,0,1,0,2,1,0,1,1,0,0,0,
                           0,0,0,1,0,0,0,0,0,1,0,0,0,1,1,4,2,1,2,0,0,0};
    constexpr int ops=int(sizeof(counts)/sizeof(counts[0]));
    static_assert(sizeof(tails)==sizeof(counts),"one tail count per opcode");
    if(op<0 || op>=ops || argc!=counts[op]) return reply(-1);
    const int trailing=tails[op];
    int64_t a[10]{};
    for(int j=1;j<argc-trailing;++j){
        if(variant_get_type(args[j])!=T(INT)) return reply(-1);
        a[j]=integer(args[j]);
    }
    switch(op){
        case 0: return reply(a[1]>=0 && a[1]<KINDS?world.define(int(a[1])):-1);
        case 1: return reply(world.spawn(a[1]));
        case 2: return reply(world.erase(a[1]));
        case 3: return reply(world.mask(a[1]));
        case 4: return reply(world.change(a[1],a[2]));
        case 5: return reply(world.count(a[1],a[2]));
        case 14: return reply(world.remaining());
        case 11: {
            // Compare in 64 bits: size_t is 32 bits on wasm32 and would truncate the count.
            if(!world.valid(a[1]) || a[2]<0 || uint64_t(a[2])>uint64_t(world.remaining())) return reply(0);
            for(int64_t i=0;i<a[2];++i) if(world.spawn(a[1])<=0) return reply(0);
            return reply(1);
        }
        case 9:
        case 13: return reply(-1); // Retired: movement and orbit are registered kernels now.
        case 10: return reply(-1); // Retired: backend query; dense storage is the only backend.
        case 15: {
            char name[MAX_NAME+1];
            return reply(read_name(args[1],name) ? Registry::get().find(name) : -1);
        }
        case 22: {
            char name[MAX_NAME+1];
            return reply(read_name(args[1],name) ? Registry::get().problem_of(name) : -1);
        }
        case 16: {
            auto k=Registry::get().at(a[1]);
            return reply(k ? k->term_count : -1);
        }
        case 17: {
            auto k=Registry::get().at(a[1]);
            if(!k || a[2]<0 || a[2]>=k->term_count) return reply(-1);
            return reply(k->terms[a[2]].kind | (k->terms[a[2]].write ? 256 : 0));
        }
        case 18: {
            auto k=Registry::get().at(a[1]);
            return reply(k ? k->param_count : -1);
        }
        case 19:
        case 57: {
            // id, required, excluded, encoded fields, encoded grids, encoded resources,
            // command slots (base | count<<32), [op 57: encoded lookup columns,]
            // dt, PackedFloat32Array params
            const int tail=op==57 ? 9 : 8;
            int fields[MAX_TERMS], grid_ids[MAX_KERNEL_GRIDS], res_ids[MAX_TERMS], look_ids[MAX_TERMS];
            int n=decode_fields(a[4],fields), g=decode_grids(a[5],grid_ids), r=decode_fields(a[6],res_ids);
            int l=op==57 ? decode_fields(a[8],look_ids) : 0;
            const int64_t slot_base=a[7] & 0xffffffff, slot_count=a[7]>>32;
            if(n<0 || g<0 || r<0 || l<0 || a[7]<0 || slot_count>MAX_COMMAND_SLOTS || slot_base>MAX_BOUND_SLOTS ||
               variant_get_type(args[tail])!=T(FLOAT) || variant_get_type(args[tail+1])!=T(PACKED_FLOAT32_ARRAY))
                return reply(0);
            const Grid *bound[MAX_KERNEL_GRIDS];
            for(int j=0;j<g;++j){
                if(grid_ids[j]>=int(inst.grids.size())) return reply(0);
                bound[j]=&inst.grids[grid_ids[j]];
            }
            float dt=float(real(args[tail]));
            auto count=length(args[tail+1]);
            if(!std::isfinite(dt) || count<0 || count>MAX_PARAMS) return reply(0);
            Storage values;
            get_variant_to_type_constructor(T(PACKED_FLOAT32_ARRAY))(&values,const_cast<V>(args[tail+1]));
            Params params;
            params.count=size_t(count);
            params.data=count ? static_cast<const float*>(first_const(F32,&values)) : nullptr;
            const int64_t t0=inst.profile==PROFILE_TIMED ? now_ns() : 0;
            const size_t records0=inst.commands.records();
            size_t rows=0;
            bool ok=run_native(world,a[1],fields,n,a[2],a[3],dt,params,Grids{bound,g},res_ids,r,
                               &inst.commands,int(slot_base),int(slot_count),inst.profile ? &rows : nullptr,
                               look_ids,l);
            if(inst.profile){
                inst.call.rows+=int64_t(rows);
                inst.call.records+=int64_t(inst.commands.records()-records0);
                if(inst.profile==PROFILE_TIMED) inst.call.elapsed_ns+=now_ns()-t0;
            }
            variant_get_ptr_destructor(T(PACKED_FLOAT32_ARRAY))(&values);
            return reply(ok);
        }
        case 23: {
            Packed ids(args[3],packed[I64]);
            if(!ids.ok || a[2]<0 || ids.n!=a[2] || !world.valid(a[1]) || uint64_t(a[2])>uint64_t(world.remaining()))
                return reply(0);
            Id *dst=ids.n ? static_cast<Id*>(first(I64,&ids.s)) : nullptr;
            if(world.spawn_many(a[1],size_t(ids.n),dst)!=size_t(ids.n)) return reply(0);
            variant_destroy(out);
            get_variant_from_type_constructor(packed[I64])(out,&ids.s);
            return;
        }
        case 24: {
            if(!field_index(a[1])) return reply(0);
            int field=int(a[1]), kind=world.kind(field);
            if(kind<=TAG) return reply(0);
            Packed ids(args[2],packed[I64]), values(args[3],packed[kind]);
            if(!ids.ok || !values.ok || ids.n!=values.n) return reply(0);
            if(!ids.n) return reply(1);
            return reply(world.put_many(static_cast<const Id*>(first_const(I64,&ids.s)),size_t(ids.n),field,
                first_const(kind,&values.s)));
        }
        case 25:
        case 26: {
            Packed ids(args[1],packed[I64]);
            if(!ids.ok) return reply(op==25 ? 0 : -2);
            auto p=ids.n ? static_cast<const Id*>(first_const(I64,&ids.s)) : nullptr;
            return reply(op==25 ? int64_t(world.erase_many(p,size_t(ids.n))) : world.first_dead(p,size_t(ids.n)));
        }
        case 27: {
            if(!field_index(a[3])) return reply(0);
            for(int j=4;j<=6;++j) if(a[j]!=-1 && !field_index(a[j])) return reply(0);
            if(variant_get_type(args[7])!=T(FLOAT) || variant_get_type(args[8])!=T(FLOAT)) return reply(0);
            Packed planes(args[9],packed[F32]);
            if(!planes.ok || planes.n%4 || variant_get_type(args[10])!=packed[F32]) return reply(0);
            const int64_t n=length(args[10]);
            if(n<0) return reply(0);
            void *buffer=inner(args[10],F32);
            const float *cull=planes.n ? static_cast<const float*>(first_const(F32,&planes.s)) : nullptr;
            float *dst=n ? static_cast<float*>(first(F32,buffer)) : nullptr;
            size_t kept=0;
            if(!world.transforms(int(a[3]),a[1],a[2],dst,size_t(n),int(a[4]),int(a[5]),int(a[6]),float(real(args[7])),
                                 cull,size_t(planes.n/4),float(real(args[8])),&kept))
                return reply(0);
            inst.visible=int64_t(kept);
            variant_destroy(out);
            get_variant_from_type_constructor(packed[F32])(out,buffer);
            return;
        }
        case 28: {
            auto k=Registry::get().at(a[1]);
            return reply(k ? k->grid_count : -1);
        }
        case 29: {
            if(!field_index(a[1]) || (a[2]!=-1 && !field_index(a[2])) || variant_get_type(args[5])!=T(FLOAT) ||
               int(inst.grids.size())>=MAX_GRIDS)
                return reply(-1);
            Grid grid;
            if(!grid.configure(world,int(a[1]),int(a[2]),a[3],a[4],float(real(args[5])))) return reply(-1);
            inst.grids.push_back(std::move(grid));
            inst.attach(inst.grids.size()-1);
            return reply(int64_t(inst.grids.size())-1);
        }
        case 30: {
            if(a[1]<0 || a[1]>=int64_t(inst.grids.size())) return reply(-1);
            const int64_t t0=inst.profile==PROFILE_TIMED ? now_ns() : 0;
            const int64_t built=inst.grids[a[1]].build(world);
            if(inst.profile==PROFILE_TIMED) inst.script_queries[a[1]].build_ns+=now_ns()-t0;
            return reply(built);
        }
        case 31: {
            inst.found.clear();
            if(a[1]<0 || a[1]>=int64_t(inst.grids.size()) || a[2]<0 || a[2]>2 ||
               a[3]<std::numeric_limits<int32_t>::min() || a[3]>std::numeric_limits<int32_t>::max() ||
               a[4]<0 || variant_get_type(args[5])!=T(VECTOR3) || variant_get_type(args[6])!=T(FLOAT))
                return reply(-1);
            const Grid &grid=inst.grids[a[1]];
            if(!grid.built()) return reply(-1);
            const int64_t t0=inst.profile==PROFILE_TIMED ? now_ns() : 0;
            float point[3];
            get_variant_to_type_constructor(T(VECTOR3))(point,const_cast<V>(args[5]));
            const float radius=float(real(args[6]));
            const int mode=int(a[2]);
            const int32_t key=int32_t(a[3]);
            auto &found=inst.found;
            // Entities destroyed since the last build are dropped; positions stay as built.
            const int64_t eligible=int64_t(query_nearest(grid,world,point,radius,mode,key,uint64_t(a[4]),found));
            if(inst.profile){
                auto &q=inst.script_queries[a[1]];
                ++q.queries;
                q.eligible+=eligible;
                q.returned+=int64_t(found.size());
                ++inst.call.queries;
                if(inst.profile==PROFILE_TIMED) inst.call.query_ns+=now_ns()-t0;
            }
            return reply(int64_t(found.size()));
        }
        case 32: {
            // Copies the last query's ids into a PackedInt64Array of exactly that size.
            Packed ids(args[1],packed[I64]);
            auto &found=inst.found;
            if(!ids.ok || uint64_t(ids.n)!=found.size()) return reply(0);
            Id *dst=ids.n ? static_cast<Id*>(first(I64,&ids.s)) : nullptr;
            for(size_t i=0;i<found.size();++i) dst[i]=found[i].id;
            found.clear();
            variant_destroy(out);
            get_variant_from_type_constructor(packed[I64])(out,&ids.s);
            return;
        }
        case 33: return reply(world.define_resource(int(a[1]<0 || a[1]>=KINDS ? -1 : a[1])));
        case 34:
        case 35: {
            int kind=world.resource_kind(a[1]<0 || a[1]>=MAX_RESOURCES ? -1 : int(a[1]));
            if(kind<0) return reply(0);
            Packed value(args[2],packed[kind]);
            if(!value.ok || value.n!=1) return reply(0);
            if(op==35) {
                std::memcpy(world.resource(int(a[1])),first_const(kind,&value.s),width[kind]);
                return reply(1);
            }
            std::memcpy(first(kind,&value.s),world.resource(int(a[1])),width[kind]);
            variant_destroy(out);
            get_variant_from_type_constructor(packed[kind])(out,&value.s);
            return;
        }
        case 36: {
            auto k=Registry::get().at(a[1]);
            return reply(k ? k->resource_count : -1);
        }
        case 37: {
            auto k=Registry::get().at(a[1]);
            if(!k || a[2]<0 || a[2]>=k->resource_count) return reply(-1);
            return reply(k->resources[a[2]].kind | (k->resources[a[2]].write ? 256 : 0));
        }
        case 38: return reply(inst.visible);
        case 39: {
            auto k=Registry::get().at(a[1]);
            return reply(k ? k->command_count : -1);
        }
        case 40: {
            auto k=Registry::get().at(a[1]);
            if(!k || a[2]<0 || a[2]>=k->command_count) return reply(-1);
            const SlotDecl &d=k->commands[a[2]];
            int64_t code=d.kind | (int64_t(d.count)<<4);
            for(int j=0;j<d.count;++j) code|=int64_t(d.kinds[j])<<(8+3*j);
            return reply(code);
        }
        case 41: {
            auto &cs=inst.commands;
            if(!world.valid(a[1]) || cs.prefabs.size()>=size_t(MAX_PREFABS)) return reply(-1);
            cs.prefabs.push_back(Prefab{a[1],{}});
            return reply(int64_t(cs.prefabs.size())-1);
        }
        case 42: {
            auto &cs=inst.commands;
            if(a[1]<0 || a[1]>=int64_t(cs.prefabs.size()) || !field_index(a[2])) return reply(0);
            Prefab &pf=cs.prefabs[size_t(a[1])];
            int field=int(a[2]), kind=world.kind(field);
            if(kind<=TAG || !(pf.mask & bit(field))) return reply(0);
            Packed value(args[3],packed[kind]);
            if(!value.ok || value.n!=1) return reply(0);
            std::array<Bytes,16> bytes{};
            std::memcpy(bytes.data(),first_const(kind,&value.s),width[kind]);
            for(auto &v:pf.values) if(v.first==field) { v.second=bytes; return reply(1); }
            pf.values.emplace_back(field,bytes);
            return reply(1);
        }
        case 43: {
            auto &cs=inst.commands;
            int kinds[MAX_TERMS];
            int n=decode_fields(a[1],kinds);
            if(n<1 || cs.channels.size()>=size_t(MAX_CHANNELS)) return reply(-1);
            Channel c;
            c.fields=n;
            for(int j=0;j<n;++j){
                if(kinds[j]<=TAG || kinds[j]>=KINDS) return reply(-1);
                c.kinds[j]=kinds[j];
            }
            cs.channels.push_back(std::move(c));
            return reply(int64_t(cs.channels.size())-1);
        }
        case 44: {
            auto &cs=inst.commands;
            int fields[MAX_TERMS];
            int n=decode_fields(a[3],fields);
            if(n<0 || cs.slots.size()>=size_t(MAX_BOUND_SLOTS)) return reply(-1);
            Slot s;
            s.kind=int(a[1]);
            s.target=int(a[2]<0 || a[2]>MAX_BOUND_SLOTS ? -1 : a[2]);
            s.count=n;
            for(int j=0;j<n;++j) s.fields[j]=fields[j];
            bool ok=false;
            switch(s.kind){
                case SPAWN_SLOT: ok=s.target>=0 && size_t(s.target)<cs.prefabs.size(); break;
                case EVENT_SLOT: ok=s.target>=0 && size_t(s.target)<cs.channels.size() && n==0; break;
                case TAG_SLOT: ok=n==0 && s.target>=0 && s.target<MAX_FIELDS && world.kind(s.target)==TAG; break;
                case FIELD_SLOT: ok=n==0 && s.target>=0 && s.target<MAX_FIELDS && world.kind(s.target)>TAG; break;
            }
            if(!ok) return reply(-1);
            cs.slots.push_back(s);
            return reply(int64_t(cs.slots.size())-1);
        }
        case 45: {
            auto &cs=inst.commands;
            if(cs.overflowed()) { cs.discard(); return reply(0); }
            if(cs.spawns()>size_t(world.remaining())) { cs.discard(); return reply(-1); }
            cs.apply(world);
            return reply(1);
        }
        case 46: inst.commands.discard(); return reply(1);
        case 50: {
            // Preflight before either command log replays: 1 ok, 0 over the limit,
            // -1 if the script's spawns (a[1]) plus the kernels' exceed capacity.
            auto &cs=inst.commands;
            if(cs.overflowed()) return reply(0);
            if(a[1]<0 || cs.spawns()+size_t(a[1])>size_t(world.remaining())) return reply(-1);
            return reply(1);
        }
        case 47: {
            auto &cs=inst.commands;
            if(a[1]<0 || a[1]>=int64_t(cs.channels.size())) return reply(-1);
            return reply(int64_t(cs.channels[size_t(a[1])].ready_rows));
        }
        case 48: {
            auto &cs=inst.commands;
            if(a[1]<0 || a[1]>=int64_t(cs.channels.size())) return reply(0);
            const Channel &c=cs.channels[size_t(a[1])];
            if(a[2]<0 || a[2]>=c.fields) return reply(0);
            int kind=c.kinds[a[2]];
            Packed column(args[3],packed[kind]);
            if(!column.ok || column.n!=int64_t(c.ready_rows)) return reply(0);
            if(column.n) std::memcpy(first(kind,&column.s),c.ready[a[2]].data(),c.ready[a[2]].size());
            variant_destroy(out);
            get_variant_from_type_constructor(packed[kind])(out,&column.s);
            return;
        }
        case 49:
            if(a[1]<1) return reply(0);
            inst.commands.limit=size_t(a[1]);
            return reply(1);
        case 51: {
            if(a[1]<PROFILE_OFF || a[1]>PROFILE_TIMED) return reply(0);
            inst.profile=int(a[1]);
            for(size_t g=0;g<inst.grids.size();++g) inst.attach(g);
            return reply(1);
        }
        case 52: {
            // [rows, elapsed ns, records, script queries, query ns] since the last take.
            Packed out6(args[1],packed[I64]);
            if(!out6.ok || out6.n!=5) return reply(0);
            const CallStats c=inst.call;
            const int64_t v[5]={c.rows,c.elapsed_ns,c.records,c.queries,c.query_ns};
            std::memcpy(first(I64,&out6.s),v,sizeof v);
            inst.call=CallStats{};
            variant_destroy(out);
            get_variant_from_type_constructor(packed[I64])(out,&out6.s);
            return;
        }
        case 53: {
            // [builds, entries built, queries, script queries, linear fallbacks, entries
            // examined, radius matches, script eligible, script returned, build ns], reset.
            if(a[1]<0 || a[1]>=int64_t(inst.grids.size())) return reply(0);
            Packed out10(args[2],packed[I64]);
            if(!out10.ok || out10.n!=10) return reply(0);
            GridStats &gs=inst.grid_stats[a[1]];
            ScriptQueries &sq=inst.script_queries[a[1]];
            const int64_t v[10]={gs.builds,gs.built,gs.queries,sq.queries,gs.linear,gs.examined,gs.matches,
                                 sq.eligible,sq.returned,sq.build_ns};
            std::memcpy(first(I64,&out10.s),v,sizeof v);
            gs=GridStats{};
            sq=ScriptQueries{};
            variant_destroy(out);
            get_variant_from_type_constructor(packed[I64])(out,&out10.s);
            return;
        }
        case 54: {
            // Op 27 with a roll column (-1 for none) after scale.
            if(!field_index(a[3])) return reply(0);
            for(int j=4;j<=7;++j) if(a[j]!=-1 && !field_index(a[j])) return reply(0);
            if(variant_get_type(args[8])!=T(FLOAT) || variant_get_type(args[9])!=T(FLOAT)) return reply(0);
            Packed planes(args[10],packed[F32]);
            if(!planes.ok || planes.n%4 || variant_get_type(args[11])!=packed[F32]) return reply(0);
            const int64_t n=length(args[11]);
            if(n<0) return reply(0);
            void *buffer=inner(args[11],F32);
            const float *cull=planes.n ? static_cast<const float*>(first_const(F32,&planes.s)) : nullptr;
            float *dst=n ? static_cast<float*>(first(F32,buffer)) : nullptr;
            size_t kept=0;
            if(!world.transforms(int(a[3]),a[1],a[2],dst,size_t(n),int(a[4]),int(a[5]),int(a[6]),float(real(args[8])),
                                 cull,size_t(planes.n/4),float(real(args[9])),&kept,int(a[7])))
                return reply(0);
            inst.visible=int64_t(kept);
            variant_destroy(out);
            get_variant_from_type_constructor(packed[F32])(out,buffer);
            return;
        }
        case 55: {
            // field, PackedInt64Array refs, packed output of the field's kind sized
            // like refs. Validity is kept for op 56.
            inst.valid.clear();
            if(!field_index(a[1])) return reply(0);
            const int field=int(a[1]), kind=world.kind(field);
            if(kind<=TAG) return reply(0);
            Packed refs(args[2],packed[I64]);
            if(!refs.ok || variant_get_type(args[3])!=packed[kind] || length(args[3])!=refs.n) return reply(0);
            void *buffer=inner(args[3],kind);
            inst.valid.resize(size_t(refs.n));
            const Id *ids=refs.n ? static_cast<const Id*>(first_const(I64,&refs.s)) : nullptr;
            void *dst=refs.n ? first(kind,buffer) : nullptr;
            if(world.gather(ids,size_t(refs.n),field,dst,inst.valid.data())<0) { inst.valid.clear(); return reply(0); }
            variant_destroy(out);
            get_variant_from_type_constructor(packed[kind])(out,buffer);
            return;
        }
        case 56: {
            // The last gather's validity as a PackedInt32Array of 1 and 0, sized to it.
            Packed mask(args[1],packed[I32]);
            if(!mask.ok || uint64_t(mask.n)!=inst.valid.size()) return reply(0);
            if(mask.n) std::memcpy(first(I32,&mask.s),inst.valid.data(),inst.valid.size()*4);
            inst.valid.clear();
            variant_destroy(out);
            get_variant_from_type_constructor(packed[I32])(out,&mask.s);
            return;
        }
        case 58: {
            auto k=Registry::get().at(a[1]);
            return reply(k ? k->lookup_count : -1);
        }
        case 59: {
            auto k=Registry::get().at(a[1]);
            if(!k || a[2]<0 || a[2]>=k->lookup_count) return reply(-1);
            return reply(k->lookups[a[2]].kind);
        }
        case 60: {
            auto k=Registry::get().at(a[1]);
            return reply(k ? int64_t(k->takes_commands) : -1);
        }
        case 20: return reply(Registry::get().size());
        case 21: {
            auto k=Registry::get().at(a[1]);
            if(!k) return reply(-1);
            Storage text;
            string_new_with_utf8_chars(&text,k->name);
            variant_destroy(out);
            get_variant_from_type_constructor(T(STRING))(out,&text);
            variant_get_ptr_destructor(T(STRING))(&text);
            return;
        }
    }
    const int64_t raw_field=op==8?a[2]:a[3];
    // -1 selects entity tokens. Reject anything else outside the field range
    // before narrowing, so 2^32 cannot alias field 0.
    if(raw_field!=-1 && !field_index(raw_field)) return reply(0);
    int field=int(raw_field);
    int kind=field==-1?I64:world.kind(field);
    if(op==12) kind=F32;
    C value=args[argc-1];
    if(kind<=TAG || variant_get_type(value)!=packed[kind]) return reply(0);
    auto n=length(value);
    if(n<0) return reply(0);
    const bool output=op==6 || op==12;
    if(output) {
        void *array=inner(value,kind);
        void *ptr=n ? first(kind,array) : nullptr;
        bool ok=op==12 ? world.transforms(field,a[1],a[2],static_cast<float*>(ptr),n) :
            world.transfer(a[1],a[2],field,ptr,n,false);
        if(!ok) return reply(0);
        variant_destroy(out);
        get_variant_from_type_constructor(packed[kind])(out,array);
        return;
    }
    Storage array;
    get_variant_to_type_constructor(packed[kind])(&array,const_cast<V>(value));
    void *ptr=n ? const_cast<void*>(first_const(kind,&array)) : nullptr;
    bool ok=op==8 ? (n==1 && world.put(a[1],field,ptr)) : world.transfer(a[1],a[2],field,ptr,n,true);
    reply(ok);
    variant_get_ptr_destructor(packed[kind])(&array);
}
void *create(void*,GDExtensionBool notify){
    Name parent("RefCounted"), type("SimStorage");
    void *obj=classdb_construct_object3(parent);
    object_set_instance(obj,type,new Instance);
    if(notify){
        Name base("Object"), method("notification");
        auto mb=classdb_get_method_bind(base,method,4023243586LL);
        int64_t what=0;
        GDExtensionBool reversed=0;
        const void *args[]={&what,&reversed};
        object_method_bind_ptrcall(mb,obj,args,nullptr);
    }
    return obj;
}
void destroy(void*,void *p){delete static_cast<Instance*>(p);}
// Kernels register from static constructors. Surface anything that went wrong
// there, including a registry left empty because constructors never ran.
void report_kernels(){
    auto &r=Registry::get();
    for(int i=0;i<r.problems();++i){
        char text[256];
        std::snprintf(text,sizeof(text),"Sim ECS: native kernel '%s' %s.",
            r.problem_name(i) ? r.problem_name(i) : "",problem_text(r.problem(i)));
        print_error(text,"sim_ecs_init",__FILE__,__LINE__,false);
    }
    if(r.size()==0)
        print_error("Sim ECS: no native kernels registered; static constructors did not run.","sim_ecs_init",__FILE__,__LINE__,false);
}
void init(void*,GDExtensionInitializationLevel level){
    if(level!=GDEXTENSION_INITIALIZATION_SCENE) return;
    report_kernels();
    Name type("SimStorage"),parent("RefCounted"),method("op"),blank("");
    GDExtensionClassCreationInfo6 info{};
    info.is_exposed=true;
    info.create_instance_func=create;
    info.free_instance_func=destroy;
    classdb_register_extension_class6(library,type,parent,&info);
    Storage empty;
    string_new_with_utf8_chars(&empty,"");
    GDExtensionPropertyInfo ret{};
    ret.type=T(NIL); ret.usage=131072; // PROPERTY_USAGE_NIL_IS_VARIANT
    ret.name=blank; ret.class_name=blank; ret.hint_string=&empty;
    GDExtensionClassMethodInfo m{};
    m.name=method; m.call_func=dispatch;
    m.method_flags=GDEXTENSION_METHOD_FLAG_NORMAL | GDEXTENSION_METHOD_FLAG_VARARG;
    m.has_return_value=true; m.return_value_info=&ret;
    classdb_register_extension_class_method(library,type,&m);
    variant_get_ptr_destructor(T(STRING))(&empty);
}
void fini(void*,GDExtensionInitializationLevel level){
    if(level==GDEXTENSION_INITIALIZATION_SCENE){
        Name type("SimStorage");
        classdb_unregister_extension_class(library,type);
    }
}
}
#ifdef _WIN32
#define SIM_EXPORT __declspec(dllexport)
#else
#define SIM_EXPORT __attribute__((visibility("default")))
#endif
extern "C" SIM_EXPORT GDExtensionBool sim_ecs_init(GDExtensionInterfaceGetProcAddress get,
 GDExtensionClassLibraryPtr lib,GDExtensionInitialization *i){
#define LOAD(name,type) name=reinterpret_cast<GDExtensionInterface##type>(get(#name)); if(!name) return false;
    IMPORTS(LOAD)
    library=lib;
    i->minimum_initialization_level=GDEXTENSION_INITIALIZATION_SCENE;
    i->initialize=init; i->deinitialize=fini; i->userdata=nullptr;
    return true;
}
