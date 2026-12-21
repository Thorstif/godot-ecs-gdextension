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
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace sim {

// std::isfinite and std::floor are library calls under MSVC, too slow per entry.
inline bool is_finite(float v) {
    uint32_t bits;
    std::memcpy(&bits, &v, 4);
    return (bits & 0x7f800000u) != 0x7f800000u;
}

// One entity found by a query.
struct Neighbor {
    Id id;       // Entity token at the last build.
    Vec3 p;      // Position at the last build; z is 0 in a 2D grid.
    int32_t key; // The grid's key column at the last build, or 0 without one.
    float d2;    // Squared distance from the query point.
};

// The one nearest-first order: squared distance, then the lower entity token.
inline bool nearer(const Neighbor &x, const Neighbor &y) {
    return x.d2 < y.d2 || (x.d2 == y.d2 && x.id < y.id);
}

// Orders found nearest first and keeps the nearest limit entries (all for 0).
// A limit below the count selects with a partial sort, O(M log K); otherwise
// everything is sorted. Both give exactly the prefix a full sort would.
inline void keep_nearest(std::vector<Neighbor> &found, uint64_t limit) {
    // A lambda, not the function itself, so the comparison inlines.
    auto order = [](const Neighbor &x, const Neighbor &y) { return nearer(x, y); };
    if (limit && limit < found.size()) {
        std::partial_sort(found.begin(), found.begin() + ptrdiff_t(limit), found.end(), order);
        found.resize(size_t(limit));
    } else {
        std::sort(found.begin(), found.end(), order);
    }
}

// Per-tick query counters for one grid, filled only while profiling is on.
struct GridStats {
    int64_t builds = 0;     // Rebuilds.
    int64_t built = 0;      // Entries snapshotted by those rebuilds.
    int64_t queries = 0;    // near() calls, native and script.
    int64_t linear = 0;     // Queries that fell back to one linear pass.
    int64_t examined = 0;   // Entries whose distance was computed.
    int64_t matches = 0;    // Entries within the radius, before any filter.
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
    std::vector<uint32_t> hash_;  // Scratch: bucket of each visited row, or SKIP.
    std::vector<Entry> entries_;
    bool built_ = false;
    GridStats *stats_ = nullptr;  // Counters while profiling, else null.

    static constexpr uint32_t SKIP = UINT32_MAX; // Position not finite.
    // Cell coordinates stay well inside int32 so ranges never overflow.
    static constexpr float LIMIT = 1073741824.0f; // 2^30
    int32_t coord(float v) const {
        float q = v * inv_;
        if (!(q > -LIMIT)) q = -LIMIT;
        if (q > LIMIT) q = LIMIT;
        // Floor: truncate, then step down where that rounded up. Exact, since
        // the truncated value is always a float.
        const int32_t i = int32_t(q);
        return i - (float(i) > q);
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
    // Count is true only while profiling, so the plain path compiles as before.
    template<int D, bool Count, class F> void near_in(const float *q, float radius, F &fn) const {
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
            int64_t matched = 0;
            for (const Entry &e : entries_) {
                float d2 = dist2<D>(e, q);
                if (d2 <= r2) {
                    if constexpr (Count) ++matched;
                    fn(neighbor(e, d2));
                }
            }
            if constexpr (Count) {
                ++stats_->queries; ++stats_->linear;
                stats_->examined += int64_t(entries_.size());
                stats_->matches += matched;
            }
            (void)matched;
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
        const Entry *const entries = entries_.data();
        int64_t examined = 0, matched = 0;
        auto flush = [&] {
            if constexpr (Count) matched += count;
            for (int k = 0; k < count; ++k) fn(neighbor(entries[hit[k]], hit_d2[k]));
            count = 0;
        };
        auto scan = [&](uint32_t from, uint32_t to, int32_t y, int32_t z) {
            if constexpr (Count) examined += int64_t(start_[to]) - int64_t(start_[from]);
            // Locals, so stores to the hit buffers cannot force reloads.
            const float at[3] = {q[0], q[1], D == 3 ? q[D - 1] : 0.0f};
            const float limit = r2;
            const int32_t first = lo[0];
            int found = count;
            for (uint32_t i = start_[from], end = start_[to]; i < end; ++i) {
                const Entry &e = entries[i];
                const float d2 = dist2<D>(e, at);
                // Unsigned, so one comparison covers both ends of the x range.
                const bool inside = (e.c[1] == y) & (D == 2 || e.c[2] == z) &
                    (uint32_t(e.c[0]) - uint32_t(first) < span) & (d2 <= limit);
                hit[found] = i;
                hit_d2[found] = d2;
                found += inside;
                if (found == BATCH) {
                    count = found;
                    flush();
                    found = 0;
                }
            }
            count = found;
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
        if constexpr (Count) {
            ++stats_->queries;
            stats_->examined += examined;
            stats_->matches += matched;
        }
        (void)examined; (void)matched;
    }

    // Two passes over the tables: count rows per bucket, then write each entry
    // straight to its final place. Rows of a bucket keep their table order.
    template<int D> size_t snapshot(World &w, Mask cols) {
        size_t row = 0, kept = 0;
        w.visit(required_, exclude_, cols, [&](const Block &b) {
            const Bytes *pos = b.col[pos_];
            for (size_t r = 0; r < b.count; ++r) {
                float p[D];
                std::memcpy(p, pos + r * sizeof p, sizeof p);
                bool ok = is_finite(p[0]) && is_finite(p[1]);
                if constexpr (D == 3) ok = ok && is_finite(p[2]);
                uint32_t h = SKIP;
                if (ok) {
                    h = bucket(coord(p[0]), coord(p[1]), D == 3 ? coord(p[D - 1]) : 0);
                    ++start_[h + 2];
                    ++kept;
                }
                hash_[row++] = h;
            }
        });
        // start_[h + 1] is bucket h's first free place while filling, which
        // leaves it at the bucket's end: exactly the start of bucket h + 1.
        for (size_t b = 2; b < start_.size(); ++b) start_[b] += start_[b - 1];
        entries_.resize(kept);
        row = 0;
        w.visit(required_, exclude_, cols, [&](const Block &b) {
            const Id *ids = static_cast<const Id *>(b.ids);
            const Bytes *pos = b.col[pos_], *key = key_ == -1 ? nullptr : b.col[key_];
            for (size_t r = 0; r < b.count; ++r) {
                const uint32_t h = hash_[row++];
                if (h == SKIP) continue;
                Entry e{};
                e.id = ids[r];
                std::memcpy(e.p, pos + r * D * 4, D * 4);
                for (int a = 0; a < D; ++a) e.c[a] = coord(e.p[a]);
                if (key) std::memcpy(&e.key, key + r * 4, 4);
                entries_[start_[h + 1]++] = e;
            }
        });
        return kept;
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
    // Counts queries and rebuilds into stats until called again with null.
    void profile(GridStats *stats) { stats_ = stats; }

    // Rebuilds the snapshot. Returns the number of entries, or -1 if unconfigured.
    int64_t build(World &w) {
        if (!dim_) return -1;
        const Mask cols = bit(pos_) | (key_ == -1 ? 0 : bit(key_));
        const size_t n = w.count(required_, exclude_);
        uint32_t buckets = 64;
        while (buckets < 2 * n && buckets < (1u << 26)) buckets <<= 1;
        buckets_ = buckets;
        start_.assign(size_t(buckets) + 2, 0);
        hash_.resize(n);
        const size_t k = dim_ == 2 ? snapshot<2>(w, cols) : snapshot<3>(w, cols);
        built_ = true;
        if (stats_) { ++stats_->builds; stats_->built += int64_t(k); }
        return int64_t(k);
    }

    // Calls fn(const Neighbor &) for every entry within radius of q (dim() floats),
    // the boundary included. Nothing for a negative or NaN radius or a non-finite point.
    template<class F> void near(const float *q, float radius, F &&fn) const {
        if (!built_ || !(radius >= 0)) return;
        for (int a = 0; a < dim_; ++a) if (!is_finite(q[a])) return;
        if (stats_) {
            if (dim_ == 2) near_in<2, true>(q, radius, fn);
            else near_in<3, true>(q, radius, fn);
        } else if (dim_ == 2) near_in<2, false>(q, radius, fn);
        else near_in<3, false>(q, radius, fn);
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

// The script query (EcsWorld.nearby): entries within radius of q whose key
// passes the filter (mode 0 any, 1 equal to key, 2 other than key) and that are
// still alive in w, nearest first, at most limit of them (0 for all). Returns
// the number eligible before the limit.
inline size_t query_nearest(const Grid &g, const World &w, const float *q, float radius, int mode, int32_t key,
                            uint64_t limit, std::vector<Neighbor> &found) {
    found.clear();
    g.near(q, radius, [&](const Neighbor &n) {
        if ((mode == 1 && n.key != key) || (mode == 2 && n.key == key) || w.mask(n.id) < 0) return;
        found.push_back(n);
    });
    const size_t eligible = found.size();
    keep_nearest(found, limit);
    return eligible;
}

} // namespace sim
