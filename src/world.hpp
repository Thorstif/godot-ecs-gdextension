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
    struct Slot {
        uint32_t gen = 1;
        Mask mask = -1;
        uint64_t row = 0; // Row in the table for mask
    };
    inline static std::atomic<uint32_t> next{1};
    uint32_t serial;
    std::vector<Slot> slots;
    std::vector<uint32_t> free_slots;
    int types = 0;
    int kinds[MAX_FIELDS]{};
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
public:
    World() : serial(next.load()) {
        while(serial < (1u<<20) && !next.compare_exchange_weak(serial,serial+1)) {}
    }
    World(const World&)=delete;
    World& operator=(const World&)=delete;
    int define(int kind) {
        if(types==MAX_FIELDS || kind<0 || kind>=KINDS) return -1;
        kinds[types]=kind;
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
        remove_row(tables.at(old),old,s.row);
        if(tables.at(old).ids.empty()) tables.erase(old);
        s.mask=-1;
        if(++s.gen < (1u<<19)) free_slots.push_back(index(id));
        return true;
    }
    bool put(Id id,int i,const void *src) {
        auto m=mask(id);
        if(m<0 || !size(i) || !(m & bit(i)) || !src) return false;
        auto &s=slots[index(id)];
        std::memcpy(tables.at(m).data[i].data()+s.row*size(i),src,size(i));
        return true;
    }
    // Copies field i of a live entity into dst. False if dead or lacking it.
    bool get(Id id,int i,void *dst) const {
        auto m=mask(id);
        if(m<0 || !size(i) || !(m & bit(i)) || !dst) return false;
        std::memcpy(dst,tables.at(m).data[i].data()+slots[index(id)].row*size(i),size(i));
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
            const bool ok=get(refs[k],i,dst+k*w);
            if(!ok) std::memset(dst+k*w,0,w);
            valid[k]=ok;
            found+=ok;
        }
        return found;
    }
    template<class F> void visit(Mask required, Mask exclude, Mask columns, F fn) {
        if(!valid(required|exclude|columns) || (columns & ~required)) return;
        for(auto &[m,t] : tables) {
            if(t.ids.empty() || (m&required)!=required || (m&exclude)) continue;
            Block b{m,t.ids.size(),t.ids.data()};
            for(int i=0;i<types;++i) if(columns&bit(i)) b.col[i]=t.data[i].data();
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
    // MultiMesh transforms, no color or custom lanes. Caller sizes the full buffer.
    // MultiMesh transforms for every matching row: 8 floats per row for a VEC2
    // position, 12 for VEC3. Optional fields (-1 for none):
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
        const size_t dim=pk==V2 ? 2 : 3;
        if(n!=count(m,ex)*dim*4 || (n && !dst) || (plane_count && !planes) || !(margin==margin)) return false;
        size_t kept=0;
        float *cursor=dst;
        visit(m,ex,cols,[&](const Block &b){
            // Fixed-size copies, so they compile to plain loads.
            auto load=[&](const Bytes *src,float *to){
                if(dim==2) std::memcpy(to,src,8);
                else std::memcpy(to,src,12);
            };
            // Drawn position of a row: interpolated when prev is given, z = 0 in 2D.
            auto drawn=[&](size_t row,float *p){
                p[2]=0.0f;
                load(b.col[pos]+row*dim*4,p);
                if(prev!=-1) {
                    float q[3]{};
                    load(b.col[prev]+row*dim*4,q);
                    for(size_t a=0;a<dim;++a) p[a]=q[a]+(p[a]-q[a])*alpha;
                }
            };
            auto emit=[&](size_t row){
                float p[3];
                drawn(row,p);
                float k=1.0f;
                if(scale!=-1) std::memcpy(&k,b.col[scale]+row*4,4);
                // Basis columns x, y, z (z unused in 2D).
                float x[3]={1,0,0}, y[3]={0,1,0}, z[3]={0,0,1};
                if(facing!=-1 && dim==2) {
                    float c=1, s=0;
                    if(kind(facing)==F32) {
                        float angle;
                        std::memcpy(&angle,b.col[facing]+row*4,4);
                        c=std::cos(angle); s=std::sin(angle);
                    } else {
                        float d[2];
                        std::memcpy(d,b.col[facing]+row*8,8);
                        float len=std::sqrt(d[0]*d[0]+d[1]*d[1]);
                        if(len>0) {c=d[0]/len; s=d[1]/len;}
                    }
                    x[0]=c; x[1]=s; y[0]=-s; y[1]=c;
                } else if(facing!=-1) {
                    float d[3];
                    std::memcpy(d,b.col[facing]+row*12,12);
                    float len=std::sqrt(d[0]*d[0]+d[1]*d[1]+d[2]*d[2]);
                    if(len>0) {
                        for(int a=0;a<3;++a) z[a]=-d[a]/len;
                        // x = up x z with up = +Y; straight up or down falls back to +X.
                        x[0]=z[2]; x[1]=0; x[2]=-z[0];
                        float xl=std::sqrt(x[0]*x[0]+x[2]*x[2]);
                        if(xl>1e-6f) {x[0]/=xl; x[2]/=xl;}
                        else {x[0]=1; x[2]=0;}
                        y[0]=z[1]*x[2]-z[2]*x[1];
                        y[1]=z[2]*x[0]-z[0]*x[2];
                        y[2]=z[0]*x[1]-z[1]*x[0];
                    }
                    if(roll!=-1) {
                        // Turn x and y about z: x' = c x + s y, y' = c y - s x.
                        float angle;
                        std::memcpy(&angle,b.col[roll]+row*4,4);
                        const float c=std::cos(angle), s=std::sin(angle);
                        for(int a=0;a<3;++a) {
                            const float xa=x[a], ya=y[a];
                            x[a]=c*xa+s*ya;
                            y[a]=c*ya-s*xa;
                        }
                    }
                }
                // Row-major 2x4 (2D) or 3x4 (3D), as MultiMesh expects. Built in a
                // local array and copied once, so stores into the buffer cannot
                // force reloads of the captured settings.
                float o[12];
                for(size_t r=0;r<3;++r) {
                    o[4*r]=x[r]*k; o[4*r+1]=y[r]*k;
                    o[4*r+2]=z[r]*k;
                    o[4*r+3]=p[r];
                }
                if(dim==2) {
                    o[2]=0.0f; o[6]=0.0f;
                    std::memcpy(cursor,o,32);
                    cursor+=8;
                } else {
                    std::memcpy(cursor,o,48);
                    cursor+=12;
                }
            };
            if(!plane_count) {
                for(size_t row=0;row<b.count;++row) emit(row);
                kept+=b.count;
                return;
            }
            // Rows are not in spatial order, so visibility is a coin flip for the
            // branch predictor. Decide it without branching and record the kept
            // rows first, then build transforms for those rows only.
            keep_.resize(b.count);
            size_t n_keep=0;
            for(size_t row=0;row<b.count;++row) {
                float p[3];
                drawn(row,p);
                bool inside=true;
                for(size_t j=0;j<plane_count;++j) {
                    const float *pl=planes+4*j;
                    float s=pl[0]*p[0];
                    s=s+pl[1]*p[1];
                    s=s+pl[2]*p[2];
                    inside&=s-pl[3]<=margin;
                }
                keep_[n_keep]=uint32_t(row);
                n_keep+=inside;
            }
            for(size_t i=0;i<n_keep;++i) emit(keep_[i]);
            kept+=n_keep;
        });
        if(visible) *visible=kept;
        return true;
    }
};
}
