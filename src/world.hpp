#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <vector>
#include <map>
#include <utility>
#include <atomic>
#ifdef _MSC_VER
#include <intrin.h>
#endif

namespace sim {
using Id = int64_t;
using Mask = int64_t;
enum Kind { TAG, I32, I64, F32, V2, V3, KINDS };
constexpr size_t width[] = {0,4,8,4,8,12};
constexpr int MAX_FIELDS = 60;
constexpr int MAX_RESOURCES = 64;
constexpr int MAX_TERMS = 8; // Columns, resources or values one kernel binding names.
constexpr size_t MAX_ROWS = (1u << 24) - 1;
constexpr Mask bit(int i) { return Mask(1) << i; }
using Bytes = unsigned char;

// Calls fn(i) for every set bit of m, lowest first. m must not be negative.
template<class F> inline void each_bit(Mask m, F fn) {
    for (uint64_t rest = uint64_t(m); rest; rest &= rest - 1) {
#ifdef _MSC_VER
        unsigned long i;
        _BitScanForward64(&i, rest);
        fn(int(i));
#else
        fn(__builtin_ctzll(rest));
#endif
    }
}
// Copies one value of w bytes (4, 8 or 12) as fixed-size loads and stores. For
// column storage only: inlined over a caller's smaller variable, the branches
// not taken draw false overrun warnings.
inline void copy_value(void *dst, const void *src, size_t w) {
    switch (w) {
        case 4: std::memcpy(dst, src, 4); break;
        case 8: std::memcpy(dst, src, 8); break;
        case 12: std::memcpy(dst, src, 12); break;
    }
}

// Script-visible vector types. Layouts are fixed by the column widths.
struct Vec2 { float x, y; };
struct Vec3 { float x, y, z; };

struct Block {
    Mask mask;
    size_t count;
    const void *ids;
    std::array<Bytes*,MAX_FIELDS> col{};
};

// All blocks are borrowed only for the duration of a visit. Single simulation thread.
class World {
    struct Table {
        Mask mask = 0;
        std::vector<Id> ids;
        std::array<std::vector<Bytes>,MAX_FIELDS> data;
    };
    struct Slot {
        uint32_t gen = 1;
        uint32_t row = 0;       // Row in table; MAX_ROWS keeps it within 24 bits.
        Table *table = nullptr; // Null while the slot is free.
    };
    inline static std::atomic<uint32_t> next{1};
    uint32_t serial;
    std::vector<Slot> slots;
    std::vector<uint32_t> free_slots;
    int types = 0;
    int kinds[MAX_FIELDS]{};
    Mask values_ = 0; // Fields that store bytes, so every kind but TAG.
    // World resources: one typed value each, zero-initialized, at fixed addresses.
    struct Resource {
        int kind = -1;
        alignas(8) Bytes data[16]{};
    };
    std::array<Resource,MAX_RESOURCES> resources_{};
    int resource_count_ = 0;
    std::vector<uint32_t> keep_; // Scratch: rows kept by transforms culling.
    static uint32_t index(Id id) { return uint32_t(id & MAX_ROWS); }
    Id encode(uint32_t i) const {
        return (Id(serial)<<43) | (Id(slots[i].gen)<<24) | i;
    }
    // Visited in mask order. Nodes never move, so slots can point at their table.
    std::map<Mask,Table> tables;
    Table &table_for(Mask m) {
        Table &t=tables[m];
        t.mask=m;
        return t;
    }
    void remove_row(Table &t, size_t r) {
        const size_t last=t.ids.size()-1;
        each_bit(t.mask & values_,[&](int i) {
            auto &v=t.data[i];
            const size_t w=size(i);
            if(last!=r) copy_value(v.data()+r*w,v.data()+last*w,w);
            v.resize(last*w);
        });
        t.ids[r]=t.ids[last];
        slots[index(t.ids[r])].row=uint32_t(r);
        t.ids.pop_back();
        if(t.ids.empty()) {const Mask m=t.mask; tables.erase(m);} // A copy: the key dies with t.
    }
    // Moves a live entity to the table for another mask, zeroing added fields.
    void move(Id id, Mask to) {
        auto &s=slots[index(id)];
        Table &old=*s.table, &dst=table_for(to);
        const size_t from=s.row, r=dst.ids.size();
        dst.ids.push_back(id);
        each_bit(to & values_,[&](int i) {
            auto &v=dst.data[i];
            const size_t w=size(i);
            v.resize((r+1)*w);
            if(old.mask & bit(i)) copy_value(v.data()+r*w,old.data[i].data()+from*w,w);
        });
        remove_row(old,from);
        s.row=uint32_t(r);
        s.table=&dst;
    }
    // Appends n zeroed entities to one table, reusing free slots first. The
    // caller has checked the mask and capacity. out may be null.
    void append(Mask m, size_t n, Id *out) {
        if(!n) return;
        Table &t=table_for(m);
        const size_t first=t.ids.size();
        t.ids.resize(first+n);
        each_bit(m & values_,[&](int i) { t.data[i].resize((first+n)*size(i)); });
        size_t fresh=slots.size();
        if(n>free_slots.size()) slots.resize(fresh+n-free_slots.size());
        for(size_t k=0;k<n;++k) {
            uint32_t i;
            if(free_slots.empty()) i=uint32_t(fresh++);
            else {i=free_slots.back(); free_slots.pop_back();}
            slots[i].row=uint32_t(first+k);
            slots[i].table=&t;
            const Id id=encode(i);
            t.ids[first+k]=id;
            if(out) out[k]=id;
        }
    }
    // Slot of a live entity of this world, or null.
    const Slot *live(Id id) const {
        const uint32_t i=index(id);
        return id>0 && i<slots.size() && encode(i)==id && slots[i].table ? &slots[i] : nullptr;
    }
    // Where a row stores value field i; the table must have it.
    Bytes *cell(const Slot &s, int i) const { return s.table->data[i].data()+s.row*size(i); }
    // Validated arguments of transforms().
    struct Drawing {
        int pos, prev, facing, scale, roll;
        bool angle; // facing holds 2D angles, not directions.
        float alpha;
        const float *planes;
        size_t plane_count;
        float margin;
    };
    // Drawn position of a row: interpolated when prev is given, z = 0 in 2D.
    template<int D> static void drawn(const Bytes *pos, const Bytes *prev, float alpha, size_t row, float *p) {
        p[2]=0.0f;
        std::memcpy(p,pos+row*D*4,D*4);
        if(prev) {
            float q[D];
            std::memcpy(q,prev+row*D*4,D*4);
            for(int a=0;a<D;++a) p[a]=q[a]+(p[a]-q[a])*alpha;
        }
    }
    // Writes the transforms of one table's kept rows to dst; returns how many.
    template<int D> size_t draw(const Block &b, const Drawing &d, float *dst) {
        const Bytes *pos=b.col[d.pos], *prev=d.prev==-1 ? nullptr : b.col[d.prev];
        const Bytes *facing=d.facing==-1 ? nullptr : b.col[d.facing];
        const Bytes *scale=d.scale==-1 ? nullptr : b.col[d.scale];
        const Bytes *roll=d.roll==-1 ? nullptr : b.col[d.roll];
        const bool angled=d.angle;
        const float alpha=d.alpha;
        auto emit=[=](size_t row, float *to){
            float p[3];
            drawn<D>(pos,prev,alpha,row,p);
            float k=1.0f;
            if(scale) std::memcpy(&k,scale+row*4,4);
            // Row-major 2x4 (2D) or 3x4 (3D), as MultiMesh expects. Built in a
            // local array and copied once.
            float o[D*4];
            if constexpr(D==2) {
                float c=1, s=0;
                if(facing && angled) {
                    float angle;
                    std::memcpy(&angle,facing+row*4,4);
                    c=std::cos(angle); s=std::sin(angle);
                } else if(facing) {
                    float f[2];
                    std::memcpy(f,facing+row*8,8);
                    const float len=std::sqrt(f[0]*f[0]+f[1]*f[1]);
                    if(len>0) {c=f[0]/len; s=f[1]/len;}
                }
                o[0]=c*k; o[1]=(facing ? -s : 0.0f)*k; o[2]=0.0f; o[3]=p[0];
                o[4]=s*k; o[5]=c*k; o[6]=0.0f; o[7]=p[1];
            } else {
                // Basis columns x, y, z.
                float x[3]={1,0,0}, y[3]={0,1,0}, z[3]={0,0,1};
                if(facing) {
                    float f[3];
                    std::memcpy(f,facing+row*12,12);
                    const float len=std::sqrt(f[0]*f[0]+f[1]*f[1]+f[2]*f[2]);
                    if(len>0) {
                        for(int a=0;a<3;++a) z[a]=-f[a]/len;
                        // x = up x z with up = +Y; straight up or down falls back to +X.
                        x[0]=z[2]; x[1]=0; x[2]=-z[0];
                        const float xl=std::sqrt(x[0]*x[0]+x[2]*x[2]);
                        if(xl>1e-6f) {x[0]/=xl; x[2]/=xl;}
                        else {x[0]=1; x[2]=0;}
                        y[0]=z[1]*x[2]-z[2]*x[1];
                        y[1]=z[2]*x[0]-z[0]*x[2];
                        y[2]=z[0]*x[1]-z[1]*x[0];
                    }
                }
                if(roll) {
                    // Turn x and y about z: x' = c x + s y, y' = c y - s x.
                    float angle;
                    std::memcpy(&angle,roll+row*4,4);
                    const float c=std::cos(angle), s=std::sin(angle);
                    for(int a=0;a<3;++a) {
                        const float xa=x[a], ya=y[a];
                        x[a]=c*xa+s*ya;
                        y[a]=c*ya-s*xa;
                    }
                }
                for(int r=0;r<3;++r) {
                    o[4*r]=x[r]*k; o[4*r+1]=y[r]*k; o[4*r+2]=z[r]*k;
                    o[4*r+3]=p[r];
                }
            }
            std::memcpy(to,o,sizeof o);
        };
        if(!d.plane_count) {
            for(size_t row=0;row<b.count;++row) emit(row,dst+row*D*4);
            return b.count;
        }
        // Rows are not in spatial order, so visibility is a coin flip for the
        // branch predictor. Decide it without branching and record the kept
        // rows first, then build transforms for those rows only.
        keep_.resize(b.count);
        uint32_t *keep=keep_.data();
        size_t kept=0;
        for(size_t row=0;row<b.count;++row) {
            float p[3];
            drawn<D>(pos,prev,alpha,row,p);
            bool inside=true;
            for(size_t j=0;j<d.plane_count;++j) {
                const float *pl=d.planes+4*j;
                float s=pl[0]*p[0];
                s=s+pl[1]*p[1];
                s=s+pl[2]*p[2];
                inside&=s-pl[3]<=d.margin;
            }
            keep[kept]=uint32_t(row);
            kept+=inside;
        }
        for(size_t i=0;i<kept;++i) emit(keep[i],dst+i*D*4);
        return kept;
    }
public:
    World() : serial(next.load()) {
        while(serial < (1u<<20) && !next.compare_exchange_weak(serial,serial+1)) {}
    }
    World(const World&)=delete;
    World& operator=(const World&)=delete;
    int define(int kind) {
        if(types==MAX_FIELDS || kind<0 || kind>=KINDS) return -1;
        kinds[types]=kind;
        if(kind!=TAG) values_|=bit(types);
        return types++;
    }
    int kind(int i) const { return i>=0 && i<types ? kinds[i] : -1; }
    // A resource is a single world-wide value of kind I32, I64, F32, V2 or V3.
    int define_resource(int kind) {
        if(resource_count_==MAX_RESOURCES || kind<=TAG || kind>=KINDS) return -1;
        resources_[resource_count_].kind=kind;
        return resource_count_++;
    }
    int resource_kind(int i) const { return i>=0 && i<resource_count_ ? resources_[i].kind : -1; }
    Bytes *resource(int i) { return resource_kind(i)<0 ? nullptr : resources_[i].data; }
    size_t size(int i) const { return kind(i)<0 ? 0 : width[kinds[i]]; }
    bool valid(Mask m) const { return m>=0 && m<bit(types); }
    Mask mask(Id id) const {
        const Slot *s=live(id);
        return s ? s->table->mask : -1;
    }
    size_t remaining() const { return serial >= (1u<<20) ? 0 : MAX_ROWS-slots.size()+free_slots.size(); }
    Id spawn(Mask m) {
        if(!valid(m) || !remaining()) return 0;
        Id id=0;
        append(m,1,&id);
        return id;
    }
    bool change(Id id, Mask to) {
        Mask old=mask(id);
        if(old<0 || !valid(to)) return false;
        if(old!=to) move(id,to);
        return true;
    }
    bool erase(Id id) {
        if(!live(id)) return false;
        auto &s=slots[index(id)];
        remove_row(*s.table,s.row);
        s.table=nullptr;
        if(++s.gen < (1u<<19)) free_slots.push_back(index(id));
        return true;
    }
    // Address of field i of a live entity, or null if dead or lacking it. Valid
    // until the next structural change.
    Bytes *find(Id id, int i) {
        return const_cast<Bytes*>(static_cast<const World*>(this)->find(id,i));
    }
    const Bytes *find(Id id, int i) const {
        const Slot *s=live(id);
        return s && size(i) && (s->table->mask & bit(i)) ? cell(*s,i) : nullptr;
    }
    bool put(Id id,int i,const void *src) {
        Bytes *dst=find(id,i);
        if(!dst || !src) return false;
        std::memcpy(dst,src,size(i));
        return true;
    }
    // Copies field i of a live entity into dst. False if dead or lacking it.
    bool get(Id id,int i,void *dst) const {
        const Bytes *src=find(id,i);
        if(!src || !dst) return false;
        std::memcpy(dst,src,size(i));
        return true;
    }
    // Bulk operations. Each validates everything before changing anything.
    // Spawns n entities with mask m into out. Returns n, or 0 if m is invalid or
    // capacity is short (then nothing is spawned).
    size_t spawn_many(Mask m, size_t n, Id *out) {
        if(!valid(m) || n>remaining() || (n && !out)) return 0;
        append(m,n,out);
        return n;
    }
    // spawn_many for callers that do not need the ids.
    bool populate(Mask m, size_t n) {
        if(!valid(m) || n>remaining()) return false;
        append(m,n,nullptr);
        return true;
    }
    // Writes one value per id into field i. False, writing nothing, if any id is
    // dead or lacks the field.
    bool put_many(const Id *ids, size_t n, int i, const void *src) {
        if(!size(i) || (n && (!ids || !src))) return false;
        for(size_t k=0;k<n;++k) if(!find(ids[k],i)) return false;
        const size_t w=size(i);
        auto bytes=static_cast<const Bytes*>(src);
        for(size_t k=0;k<n;++k) copy_value(cell(slots[index(ids[k])],i),bytes+k*w,w);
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
    // Copies field i of each referenced entity into out (n values, in the order
    // of refs) and sets valid[k] to 1 where refs[k] is a live entity of this
    // world that has the field, else to 0 with out[k] zeroed. Returns how many
    // were valid, or -1 (writing nothing) if i is not a value field.
    int64_t gather(const Id *refs, size_t n, int i, void *out, int32_t *valid) const {
        const size_t w=size(i);
        if(!w || (n && (!refs || !out || !valid))) return -1;
        auto *dst=static_cast<Bytes*>(out);
        int64_t found=0;
        for(size_t k=0;k<n;++k) {
            const Bytes *src=find(refs[k],i);
            const bool ok=src!=nullptr;
            if(ok) copy_value(dst+k*w,src,w);
            else std::memset(dst+k*w,0,w);
            valid[k]=ok;
            found+=ok;
        }
        return found;
    }
    template<class F> void visit(Mask required, Mask exclude, Mask columns, F fn) {
        if(!valid(required|exclude|columns) || (columns & ~required)) return;
        for(auto &entry : tables) {
            const Mask m=entry.first;
            Table &t=entry.second;
            if(t.ids.empty() || (m&required)!=required || (m&exclude)) continue;
            Block b{m,t.ids.size(),t.ids.data()};
            each_bit(columns,[&](int i) { b.col[i]=t.data[i].data(); });
            fn(b);
        }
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
    // MultiMesh transforms for every matching row, without color or custom
    // lanes: 8 floats per row for a VEC2 position, 12 for VEC3. dst is the full
    // buffer. Optional fields (-1 for none):
    //   prev    same kind as pos; drawn position is prev + (pos - prev) * alpha.
    //   facing  2D: F32 angle in radians or VEC2 direction, 0 / +X faces +X.
    //           3D: VEC3 direction, which the mesh's -Z axis is turned toward.
    //           A zero direction leaves the basis unrotated.
    //   scale   F32 uniform scale.
    //   roll    3D only, with facing: F32 angle in radians about the mesh's
    //           local Z axis after facing, the same as
    //           Basis.looking_at(facing) * Basis(Vector3.BACK, roll).
    // planes: plane_count planes of 4 floats (normal x, y, z, d). A row is kept
    // only if normal . p - d <= margin for every plane, where p is the drawn
    // position (z = 0 in 2D). Kept rows are packed at the front of dst and the
    // rest of dst is left as it was; *visible, when given, receives their count.
    // Presentation only: uses sqrt, sin and cos, so results are not bit-exact
    // across platforms. Never feed them back into the simulation.
    bool transforms(int pos, Mask m, Mask ex, float *dst, size_t n,
                    int prev = -1, int facing = -1, int scale = -1, float alpha = 1.0f,
                    const float *planes = nullptr, size_t plane_count = 0, float margin = 0.0f,
                    size_t *visible = nullptr, int roll = -1) {
        const int pk=kind(pos);
        if((pk!=V2 && pk!=V3) || !valid(m|ex) || !(alpha>=0.0f && alpha<=1.0f)) return false;
        if(prev!=-1 && kind(prev)!=pk) return false;
        if(facing!=-1 && !(pk==V2 ? (kind(facing)==F32 || kind(facing)==V2) : kind(facing)==V3)) return false;
        if(scale!=-1 && kind(scale)!=F32) return false;
        if(roll!=-1 && (pk!=V3 || facing==-1 || kind(roll)!=F32)) return false;
        Mask cols=bit(pos);
        for(int f : {prev, facing, scale, roll}) if(f!=-1) cols|=bit(f);
        m|=cols;
        if(m & ex) return false;
        const size_t lanes=pk==V2 ? 8 : 12;
        if(n!=count(m,ex)*lanes || (n && !dst) || (plane_count && !planes) || !(margin==margin)) return false;
        const Drawing d{pos, prev, facing, scale, roll, facing!=-1 && kind(facing)==F32, alpha, planes, plane_count, margin};
        size_t kept=0;
        visit(m,ex,cols,[&](const Block &b){
            kept+=pk==V2 ? draw<2>(b,d,dst+kept*lanes) : draw<3>(b,d,dst+kept*lanes);
        });
        if(visible) *visible=kept;
        return true;
    }
};
}
