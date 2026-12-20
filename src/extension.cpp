#include "../gdextension_interface.h"
#include "world.hpp"
#include <cmath>
#include <limits>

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
 X(variant_get_ptr_destructor,VariantGetPtrDestructor) \
 X(get_variant_from_type_constructor,GetVariantFromTypeConstructor) \
 X(get_variant_to_type_constructor,GetVariantToTypeConstructor) \
 X(variant_get_type,VariantGetType) \
 X(variant_destroy,VariantDestroy) \
 X(variant_call,VariantCall) \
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
// Opcodes: define, spawn, erase, mask, change, count, read, write, put, integrate, backend.
void dispatch(void*,void *instance,const C *args,GDExtensionInt argc,V out,GDExtensionCallError *error){
    auto &world=*static_cast<World*>(instance);
    *error={};
    auto reply=[&](int64_t v){
        variant_destroy(out);
        get_variant_from_type_constructor(T(INT))(out,&v);
    };
    if(argc<1 || variant_get_type(args[0])!=T(INT)) return reply(-1);
    auto op=integer(args[0]);
    constexpr int counts[]={2,2,2,2,3,3,5,5,4,6,1,3,5,6,1};
    if(op<0 || op>14 || argc!=counts[op]) return reply(-1);
    int64_t a[6]{};
    for(int j=1;j<argc-((op>=6 && op<=9) || op==12 || op==13 ?1:0);++j){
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
            if(!world.valid(a[1]) || a[2]<0 || size_t(a[2])>world.remaining()) return reply(0);
            for(int64_t i=0;i<a[2];++i) world.spawn(a[1]);
            return reply(1);
        }
        case 13:
        case 9: {
            if(variant_get_type(args[5])!=T(FLOAT) || !field_index(a[1]) || !field_index(a[2])) return reply(0);
            double dt;
            get_variant_to_type_constructor(T(FLOAT))(&dt,const_cast<V>(args[5]));
            return reply(std::isfinite(float(dt)) && world.integrate(int(a[1]),int(a[2]),float(dt),a[3],a[4],op==13));
        }
        case 10:
#ifdef SIM_FLECS
            return reply(1);
#else
            return reply(0);
#endif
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
    Storage array;
    get_variant_to_type_constructor(packed[kind])(&array,const_cast<V>(value));
    bool output=op==6 || op==12;
    void *ptr=!n?nullptr:(output?first(kind,&array):const_cast<void*>(first_const(kind,&array)));
    bool ok=op==12 ? world.transforms(field,a[1],a[2],static_cast<float*>(ptr),n) :
        op==8 ? (n==1 && world.put(a[1],field,ptr)) :
        world.transfer(a[1],a[2],field,ptr,n,op==7);
    if(output && ok){
        variant_destroy(out);
        get_variant_from_type_constructor(packed[kind])(out,&array);
    }else reply(ok);
    variant_get_ptr_destructor(packed[kind])(&array);
}
void *create(void*,GDExtensionBool notify){
    Name parent("RefCounted"), type("SimStorage");
    void *obj=classdb_construct_object3(parent);
    object_set_instance(obj,type,new World);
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
void destroy(void*,void *p){delete static_cast<World*>(p);}
void init(void*,GDExtensionInitializationLevel level){
    if(level!=GDEXTENSION_INITIALIZATION_SCENE) return;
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
