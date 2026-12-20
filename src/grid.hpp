#pragma once
// Uniform spatial grid over one VEC2 or VEC3 position column.
//
// build() snapshots every matching entity (token, position, optional I32 key)
// into a hashed grid with a counting sort: two passes over the tables, no
// per-entity allocation, and buffers that keep their capacity between builds.
// near() visits every snapshot entry within a radius of a point. Results come in
// a fixed order for a given world history, so simulations stay deterministic.
//
// The grid is a snapshot: entries keep the positions, keys and tokens of the
// last build until the next one. Entities with a non-finite position coordinate
// are left out.
#include "world.hpp"
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace sim {

// One entity found by a query.
struct Neighbor {
    Id id;       // Entity token at the last build.
    Vec3 p;      // Position at the last build; z is 0 in a 2D grid.
    int32_t key; // The grid's key column at the last build, or 0 without one.
    float d2;    // Squared distance from the query point.
};

class Grid {
    struct Entry {
        Id id;
        float p[3];
        int32_t c[3];
        int32_t key;
    };
    int pos_ = -1, key_ = -1, dim_ = 0;
    Mask required_ = 0, exclude_ = 0;
    float cell_ = 1.0f, inv_ = 1.0f;
    uint32_t buckets_ = 0;        // Power of two once built.
    std::vector<uint32_t> start_; // Bucket b holds entries [start_[b], start_[b+1]).
    std::vector<uint32_t> cursor_;
    std::vector<uint32_t> hash_;  // Scratch: bucket of each snapshot entry.
    std::vector<Entry> scratch_;
    std::vector<Entry> entries_;
    bool built_ = false;

    // Cell coordinates stay well inside int32 so ranges never overflow.
    static constexpr float LIMIT = 1073741824.0f; // 2^30
    int32_t coord(float v) const {
        float q = std::floor(v * inv_);
        if (!(q > -LIMIT)) q = -LIMIT;
        if (q > LIMIT) q = LIMIT;
        return int32_t(q);
    }
    // Linear in x, so a row of neighbouring cells sits in consecutive buckets and
    // a query reads mostly contiguous memory. y and z scatter rows by large odd
    // multipliers.
    uint32_t bucket(int32_t x, int32_t y, int32_t z) const {
        return (uint32_t(x) + uint32_t(y) * 2654435761u + uint32_t(z) * 2246822519u) & (buckets_ - 1);
    }
    Neighbor neighbor(const Entry &e, float d2) const {
        return Neighbor{e.id, Vec3{e.p[0], e.p[1], e.p[2]}, e.key, d2};
    }
    // Summed axis by axis from x, the same as 0 + dx*dx + dy*dy (+ dz*dz).
    template<int D> static float dist2(const Entry &e, const float *q) {
        const float dx = e.p[0] - q[0], dy = e.p[1] - q[1];
        float d2 = dx * dx;
        d2 = d2 + dy * dy;
        if constexpr (D == 3) {
            const float dz = e.p[2] - q[2];
            d2 = d2 + dz * dz;
        }
        return d2;
    }
    template<int D, class F> void near_in(const float *q, float radius, F &fn) const {
        const float r2 = radius * radius;
        int32_t lo[3] = {0, 0, 0}, hi[3] = {0, 0, 0};
        uint64_t cells = 1;
        for (int a = 0; a < D; ++a) {
            lo[a] = coord(q[a] - radius);
            hi[a] = coord(q[a] + radius);
            cells *= uint64_t(int64_t(hi[a]) - lo[a] + 1);
            if (cells > buckets_) break;
        }
        // Wider than the table: one linear pass is cheaper and visits each entry once.
        if (cells > buckets_) {
            for (const Entry &e : entries_) {
                float d2 = dist2<D>(e, q);
                if (d2 <= r2) fn(neighbor(e, d2));
            }
            return;
        }
        // A row of cells along x occupies consecutive buckets (wrapping at most
        // once), so each row is one or two contiguous entry ranges. Other cells
        // can share those buckets; an entry counts only inside its own cell.
        // Hits are gathered without branching on the distance, which is
        // unpredictable, then reported in scan order.
        const uint32_t span = uint32_t(int64_t(hi[0]) - lo[0] + 1);
        constexpr int BATCH = 64;
        uint32_t hit[BATCH];
        float hit_d2[BATCH];
        int count = 0;
        auto flush = [&] {
            for (int k = 0; k < count; ++k) fn(neighbor(entries_[hit[k]], hit_d2[k]));
            count = 0;
        };
        auto scan = [&](uint32_t from, uint32_t to, int32_t y, int32_t z) {
            for (uint32_t i = start_[from], end = start_[to]; i < end; ++i) {
                const Entry &e = entries_[i];
                const float d2 = dist2<D>(e, q);
                const bool inside = (e.c[1] == y) & (e.c[2] == z) & (e.c[0] >= lo[0]) & (e.c[0] <= hi[0]) & (d2 <= r2);
                hit[count] = i;
                hit_d2[count] = d2;
                count += inside;
                if (count == BATCH) flush();
            }
        };
        for (int32_t z = lo[2]; z <= hi[2]; ++z)
            for (int32_t y = lo[1]; y <= hi[1]; ++y) {
                const uint32_t b = bucket(lo[0], y, z);
                if (span <= buckets_ - b) scan(b, b + span, y, z);
                else {
                    scan(b, buckets_, y, z);
                    scan(0, span - (buckets_ - b), y, z);
                }
            }
        flush();
    }

public:
    // pos: a VEC2 or VEC3 field. key: an I32 field or -1. cell: edge length,
    // ideally about the most common query radius. Fails without changing anything.
    bool configure(const World &w, int pos, int key, Mask required, Mask exclude, float cell) {
        int k = w.kind(pos);
        if ((k != V2 && k != V3) || (key != -1 && w.kind(key) != I32) || !std::isfinite(cell) ||
            !(cell > 0) || !std::isfinite(1.0f / cell))
            return false;
        Mask cols = bit(pos) | (key == -1 ? 0 : bit(key));
        if (!w.valid(required | exclude) || ((required | cols) & exclude)) return false;
        pos_ = pos; key_ = key; dim_ = k == V2 ? 2 : 3;
        required_ = required | cols; exclude_ = exclude;
        cell_ = cell; inv_ = 1.0f / cell;
        built_ = false;
        entries_.clear();
        return true;
    }
    bool configured() const { return dim_ != 0; }
    bool built() const { return built_; }
    int dim() const { return dim_; }
    int position_field() const { return pos_; }
    float cell() const { return cell_; }
    size_t size() const { return entries_.size(); }

    // Rebuilds the snapshot. Returns the number of entries, or -1 if unconfigured.
    int64_t build(World &w) {
        if (!dim_) return -1;
        const Mask cols = bit(pos_) | (key_ == -1 ? 0 : bit(key_));
        const size_t n = w.count(required_, exclude_);
        uint32_t buckets = 64;
        while (buckets < 2 * n && buckets < (1u << 26)) buckets <<= 1;
        buckets_ = buckets;
        start_.assign(size_t(buckets) + 1, 0);
        scratch_.resize(n);
        hash_.resize(n);
        size_t k = 0;
        w.visit(required_, exclude_, cols, [&](const Block &b) {
            const Id *ids = static_cast<const Id *>(b.ids);
            for (size_t r = 0; r < b.count; ++r) {
                Entry e{};
                e.id = ids[r];
                std::memcpy(e.p, b.col[pos_] + r * size_t(dim_) * 4, size_t(dim_) * 4);
                bool finite = true;
                for (int a = 0; a < dim_; ++a) finite = finite && std::isfinite(e.p[a]);
                if (!finite) continue;
                for (int a = 0; a < dim_; ++a) e.c[a] = coord(e.p[a]);
                if (key_ != -1) std::memcpy(&e.key, b.col[key_] + r * 4, 4);
                uint32_t h = bucket(e.c[0], e.c[1], e.c[2]);
                scratch_[k] = e;
                hash_[k] = h;
                ++start_[h + 1];
                ++k;
            }
        });
        for (uint32_t b = 0; b < buckets; ++b) start_[b + 1] += start_[b];
        cursor_.assign(start_.begin(), start_.end() - 1);
        entries_.resize(k);
        for (size_t i = 0; i < k; ++i) entries_[cursor_[hash_[i]]++] = scratch_[i];
        built_ = true;
        return int64_t(k);
    }

    // Calls fn(const Neighbor &) for every entry within radius of q (dim() floats),
    // the boundary included. Nothing for a negative or NaN radius or a non-finite point.
    template<class F> void near(const float *q, float radius, F &&fn) const {
        if (!built_ || !(radius >= 0)) return;
        for (int a = 0; a < dim_; ++a) if (!std::isfinite(q[a])) return;
        if (dim_ == 2) near_in<2>(q, radius, fn);
        else near_in<3>(q, radius, fn);
    }
    template<class F> void near(Vec2 q, float radius, F &&fn) const {
        const float p[3] = {q.x, q.y, 0.0f};
        near(p, radius, fn);
    }
    template<class F> void near(Vec3 q, float radius, F &&fn) const {
        const float p[3] = {q.x, q.y, q.z};
        near(p, radius, fn);
    }
};

} // namespace sim
