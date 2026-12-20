#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <vector>
#include <map>
#include <utility>
#include <atomic>
#ifdef SIM_FLECS
#include "flecs.h"
#endif

namespace sim {
using Id = int64_t;
using Mask = int64_t;
enum Kind { TAG, I32, I64, F32, V2, V3, KINDS };
constexpr size_t width[] = {0,4,8,4,8,12};
constexpr int MAX_FIELDS = 60;
constexpr size_t MAX_ROWS = (1u << 24) - 1;
constexpr Mask bit(int i) { return Mask(1) << i; }
using Bytes = unsigned char;

struct Block {
    Mask mask;
    size_t count;
    const void *ids;
    std::array<Bytes*,MAX_FIELDS> col{};
};

// All blocks are borrowed only for the duration of a visit. Single simulation thread.
class World {
    struct Slot {
        uint32_t gen = 1;
        Mask mask = -1;
        uint64_t row = 0; // dense row or Flecs entity
    };
    inline static std::atomic<uint32_t> next{1};
    uint32_t serial;
    std::vector<Slot> slots;
    std::vector<uint32_t> free_slots;
    int types = 0;
    int kinds[MAX_FIELDS]{};
    static uint32_t index(Id id) { return uint32_t(id & MAX_ROWS); }
    Id encode(uint32_t i) const {
        return (Id(serial)<<43) | (Id(slots[i].gen)<<24) | i;
    }
#ifdef SIM_FLECS
    ecs_world_t *ecs = ecs_mini();
    ecs_entity_t fields[MAX_FIELDS]{}, token{};
    ecs_query_t *all{};
    ecs_entity_t component(int size, int alignment) {
        ecs_component_desc_t desc{};
        desc.type.size = size;
        desc.type.alignment = alignment;
        return ecs_component_init(ecs, &desc);
    }
    void move(Id id, Mask to) {
        auto &s = slots[index(id)];
        Mask old = s.mask;
        if (old == -1) {
            s.row = ecs_new(ecs);
            ecs_set_id(ecs,s.row,token,sizeof(id),&id);
            old = 0;
        }
        Bytes zero[16]{};
        for (int i=0;i<types;++i) {
            if (!((old ^ to) & bit(i))) continue;
            if (!(to & bit(i))) ecs_remove_id(ecs,s.row,fields[i]);
            else if (size(i)) ecs_set_id(ecs,s.row,fields[i],size(i),zero);
            else ecs_add_id(ecs,s.row,fields[i]);
        }
        s.mask = to;
    }
#else
    struct Table {
        std::vector<Id> ids;
        std::array<std::vector<Bytes>,MAX_FIELDS> data;
    };
    std::map<Mask,Table> tables;
    void remove_row(Table &t, Mask m, size_t r) {
        const size_t last = t.ids.size()-1;
        for (int i=0;i<types;++i) if ((m & bit(i)) && size(i)) {
            auto &v=t.data[i];
            size_t w=size(i);
            if (last!=r) std::memcpy(v.data()+r*w,v.data()+last*w,w);
            v.resize(last*w);
        }
        t.ids[r]=t.ids.back();
        slots[index(t.ids[r])].row=r;
        t.ids.pop_back();
    }
    void move(Id id, Mask to) {
        auto &s=slots[index(id)];
        Table *old=s.mask<0 ? nullptr : &tables.at(s.mask);
        auto &dst=tables[to];
        size_t r=dst.ids.size();
        dst.ids.push_back(id);
        for(int i=0;i<types;++i) if ((to & bit(i)) && size(i)) {
            auto &v=dst.data[i];
            size_t w=size(i);
            v.resize((r+1)*w);
            if(old && (s.mask & bit(i)))
                std::memcpy(v.data()+r*w,old->data[i].data()+s.row*w,w);
        }
        if(old) {
            remove_row(*old,s.mask,s.row);
            if(old->ids.empty()) tables.erase(s.mask);
        }
        s.row=r;
        s.mask=to;
    }
#endif
public:
    World() : serial(next.load()) {
        while(serial < (1u<<20) && !next.compare_exchange_weak(serial,serial+1)) {}
#ifdef SIM_FLECS
        token=component(8,alignof(Id));
        ecs_query_desc_t q{};
        q.terms[0].id=token;
        q.cache_kind=EcsQueryCacheAuto;
        all=ecs_query_init(ecs,&q);
#endif
    }
    ~World() {
#ifdef SIM_FLECS
        if(all) ecs_query_fini(all);
        ecs_fini(ecs);
#endif
    }
    World(const World&)=delete;
    World& operator=(const World&)=delete;
    int define(int kind) {
        if(types==MAX_FIELDS || kind<0 || kind>=KINDS) return -1;
        kinds[types]=kind;
#ifdef SIM_FLECS
        fields[types]=kind==TAG ? ecs_new(ecs) : component(int(width[kind]),kind==I64?int(alignof(Id)):4);
#endif
        return types++;
    }
    int kind(int i) const { return i>=0 && i<types ? kinds[i] : -1; }
    size_t size(int i) const { return kind(i)<0 ? 0 : width[kinds[i]]; }
    bool valid(Mask m) const { return m>=0 && m<bit(types); }
    Mask mask(Id id) const {
        uint32_t i=index(id);
        return id>0 && i<slots.size() && encode(i)==id ? slots[i].mask : -1;
    }
    size_t remaining() const { return serial >= (1u<<20) ? 0 : MAX_ROWS-slots.size()+free_slots.size(); }
    Id spawn(Mask m) {
        if(!valid(m) || !remaining()) return 0;
        uint32_t i;
        if(free_slots.empty()) {i=uint32_t(slots.size()); slots.emplace_back();}
        else {i=free_slots.back(); free_slots.pop_back();}
        Id id=encode(i);
        move(id,m);
        return id;
    }
    bool change(Id id, Mask to) {
        Mask old=mask(id);
        if(old<0 || !valid(to)) return false;
        if(old!=to) move(id,to);
        return true;
    }
    bool erase(Id id) {
        Mask old=mask(id);
        if(old<0) return false;
        auto &s=slots[index(id)];
#ifdef SIM_FLECS
        ecs_delete(ecs,s.row);
#else
        remove_row(tables.at(old),old,s.row);
        if(tables.at(old).ids.empty()) tables.erase(old);
#endif
        s.mask=-1;
        if(++s.gen < (1u<<19)) free_slots.push_back(index(id));
        return true;
    }
    bool put(Id id,int i,const void *src) {
        auto m=mask(id);
        if(m<0 || !size(i) || !(m & bit(i)) || !src) return false;
        auto &s=slots[index(id)];
#ifdef SIM_FLECS
        ecs_set_id(ecs,s.row,fields[i],size(i),src);
#else
        std::memcpy(tables.at(m).data[i].data()+s.row*size(i),src,size(i));
#endif
        return true;
    }
    // Bulk operations. Each validates everything before changing anything.
    // Spawns n entities with mask m into out. Returns n, or 0 if m is invalid or
    // capacity is short (then nothing is spawned).
    size_t spawn_many(Mask m, size_t n, Id *out) {
        if(!valid(m) || n>remaining() || (n && !out)) return 0;
        for(size_t k=0;k<n;++k) out[k]=spawn(m);
        return n;
    }
    // Writes one value per id into field i. False, writing nothing, if any id is
    // dead or lacks the field.
    bool put_many(const Id *ids, size_t n, int i, const void *src) {
        if(!size(i) || (n && (!ids || !src))) return false;
        for(size_t k=0;k<n;++k) {
            auto m=mask(ids[k]);
            if(m<0 || !(m & bit(i))) return false;
        }
        auto bytes=static_cast<const unsigned char*>(src);
        for(size_t k=0;k<n;++k) put(ids[k],i,bytes+k*size(i));
        return true;
    }
    // Destroys the ids that are alive, skipping dead and repeated ones. Returns
    // how many were destroyed.
    size_t erase_many(const Id *ids, size_t n) {
        size_t erased=0;
        for(size_t k=0;k<n;++k) erased+=erase(ids[k]);
        return erased;
    }
    // Index of the first id that is not alive, or -1.
    int64_t first_dead(const Id *ids, size_t n) const {
        for(size_t k=0;k<n;++k) if(mask(ids[k])<0) return int64_t(k);
        return -1;
    }
    template<class F> void visit(Mask required, Mask exclude, Mask columns, F fn) {
        if(!valid(required|exclude|columns) || (columns & ~required)) return;
#ifdef SIM_FLECS
        auto it=ecs_query_iter(ecs,all);
        while(ecs_query_next(&it)) {
            if(!it.count) continue;
            auto ids=ecs_table_get_id(ecs,it.table,token,it.offset);
            Id first;
            std::memcpy(&first,ids,sizeof(first));
            Mask m=mask(first);
            if((m&required)!=required || (m&exclude)) continue;
            Block b{m,size_t(it.count),ids};
            for(int i=0;i<types;++i) if((columns&bit(i)) && size(i))
                b.col[i]=static_cast<Bytes*>(ecs_table_get_id(ecs,it.table,fields[i],it.offset));
            fn(b);
        }
#else
        for(auto &[m,t] : tables) {
            if(t.ids.empty() || (m&required)!=required || (m&exclude)) continue;
            Block b{m,t.ids.size(),t.ids.data()};
            for(int i=0;i<types;++i) if(columns&bit(i)) b.col[i]=t.data[i].data();
            fn(b);
        }
#endif
    }
    size_t count(Mask m,Mask ex) {
        size_t n=0;
        visit(m,ex,0,[&](const Block &b){n+=b.count;});
        return n;
    }
    // Transfer one complete matching column. -1 selects read-only entity tokens.
    bool transfer(Mask m,Mask ex,int i,void *buf,size_t n,bool write) {
        if(!valid(m|ex) || (i==-1 ? write : (!size(i)||!(m&bit(i)))) ||
           count(m,ex)!=n || (n && !buf)) return false;
        auto *p=static_cast<Bytes*>(buf);
        visit(m,ex,i==-1?0:bit(i),[&](const Block &b){
            size_t bytes=b.count*(i==-1?sizeof(Id):size(i));
            if(write) std::memcpy(b.col[i],p,bytes);
            else std::memcpy(p,i==-1?b.ids:b.col[i],bytes);
            p+=bytes;
        });
        return true;
    }
    // MultiMesh transforms, no color or custom lanes. Caller sizes the full buffer.
    bool transforms(int pos, Mask m, Mask ex, float *dst, size_t n) {
        if((kind(pos)!=V2 && kind(pos)!=V3) || !valid(m|ex)) return false;
        m|=bit(pos);
        const size_t dim=kind(pos)==V2 ? 2 : 3;
        if(n!=count(m,ex)*dim*4 || (n && !dst)) return false;
        visit(m,ex,bit(pos),[&](const Block &b){
            for(size_t row=0;row<b.count;++row) {
                for(size_t axis=0;axis<dim;++axis) {
                    *dst++=axis==0; *dst++=axis==1; *dst++=axis==2;
                    std::memcpy(dst++,b.col[pos]+(row*dim+axis)*4,4);
                }
            }
        });
        return true;
    }
};
}
