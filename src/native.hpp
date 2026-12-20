#pragma once
// Typed native system API (design section 04).
//
// A kernel is a captureless function over the rows of one matching table:
//
//     static const sim::Registrar drag{"drag_vec2",
//         [](sim::Rows<sim::Write<sim::Vec2>> rows, float dt, sim::Params p) {
//             auto v = rows.col<0>();
//             const float keep = 1.0f - p[0] * dt;
//             for (size_t i = 0; i < rows.size(); ++i) { v[i].x = v[i].x * keep; v[i].y = v[i].y * keep; }
//         }, 1};
//
// Registration happens at static-initialization time, so dropping a .cpp file
// into src/ or systems/ and rebuilding is enough: the bridge dispatch table
// never changes. Scripts bind kernel terms to named columns with
// EcsWorld.add_native_system(). Kernels must not call Godot, allocate per row
// or keep pointers past the call.
//
// A kernel that takes a fourth Grids argument and declares a grid count can
// query spatial grids that the script binds (see grid.hpp):
//
//     static const sim::Registrar count_near{"count_near",
//         [](sim::Rows<sim::Write<int32_t>, sim::Read<sim::Vec2>> rows, float, sim::Params p, sim::Grids g) {
//             auto n = rows.col<0>();
//             auto pos = rows.col<1>();
//             for (size_t i = 0; i < rows.size(); ++i) {
//                 n[i] = 0;
//                 g[0].near(pos[i], p[0], [&](const sim::Neighbor &) { ++n[i]; });
//             }
//         }, 1, 1};
//
// A last Res<...> argument binds world resources, typed like Rows terms:
//
//     [](sim::Rows<sim::Read<float>> rows, float, sim::Params, sim::Res<sim::Write<float>> total) {
//         auto x = rows.col<0>();
//         for (size_t i = 0; i < rows.size(); ++i) total.get<0>() += x[i];
//     }
//
// Accepted signatures: (Rows, float, Params), then optionally Grids, then
// optionally Res<...>, in that order.
#include "world.hpp"
#include "grid.hpp"
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <tuple>
#include <type_traits>

namespace sim {

template<class T> struct kind_of { static constexpr int value = -1; };
template<> struct kind_of<int32_t> { static constexpr int value = I32; };
template<> struct kind_of<int64_t> { static constexpr int value = I64; };
template<> struct kind_of<float> { static constexpr int value = F32; };
template<> struct kind_of<Vec2> { static constexpr int value = V2; };
template<> struct kind_of<Vec3> { static constexpr int value = V3; };

template<class T> struct Read { using type = T; static constexpr bool write = false; };
template<class T> struct Write { using type = T; static constexpr bool write = true; };

// Eight 6-bit field indices plus a 4-bit count fit one int64 bridge argument.
constexpr int MAX_TERMS = 8;
constexpr int MAX_KERNELS = 256;
constexpr int MAX_PARAMS = 64;
constexpr int MAX_PROBLEMS = MAX_KERNELS;
constexpr size_t MAX_NAME = 127; // UTF-8 bytes; the bridge looks names up in a 128-byte buffer.
constexpr int MAX_KERNEL_GRIDS = 4;

// Why a registration failed. A duplicate name disables every kernel with that name.
enum Problem { NO_PROBLEM, DUPLICATE_NAME, BAD_PARAMS, REGISTRY_FULL, EMPTY_NAME, LONG_NAME, BAD_GRIDS };

struct Term { int kind; bool write; };

// Read-only per-system constants supplied at registration (count is checked).
struct Params {
    const float *data = nullptr;
    size_t count = 0;
    float operator[](size_t i) const { return data[i]; }
    size_t size() const { return count; }
};

// The grids bound to a kernel, in binding order, built and read-only for the call.
struct Grids {
    const Grid *const *items = nullptr;
    int count = 0;
    const Grid &operator[](int i) const { return *items[i]; }
    int size() const { return count; }
};

template<class TermT> constexpr bool valid_term() {
    using T = typename TermT::type;
    return kind_of<T>::value > TAG && std::is_trivially_copyable<T>::value &&
        std::is_standard_layout<T>::value && sizeof(T) == width[kind_of<T>::value] &&
        alignof(T) <= alignof(Id);
}

// Bounded views of one table for the duration of a call. col<I>() is T* for
// Write terms and const T* for Read terms. Terms always bind distinct columns.
template<class... Terms>
class Rows {
    static_assert(sizeof...(Terms) >= 1 && sizeof...(Terms) <= MAX_TERMS, "1 to 8 terms");
    static_assert((valid_term<Terms>() && ...), "Terms must be Read<T> or Write<T> of int32_t, int64_t, float, Vec2 or Vec3");
    const Block *block_;
    const int *fields_;
public:
    static constexpr int count = int(sizeof...(Terms));
    Rows(const Block &block, const int *fields) : block_(&block), fields_(fields) {}
    size_t size() const { return block_->count; }
    // Entity tokens of these rows, in the same order as the columns.
    const Id *ids() const { return static_cast<const Id *>(block_->ids); }
    template<size_t I> auto col() const {
        using TermI = std::tuple_element_t<I, std::tuple<Terms...>>;
        using T = typename TermI::type;
        Bytes *p = block_->col[fields_[I]];
        if constexpr (TermI::write) return reinterpret_cast<T *>(p);
        else return reinterpret_cast<const T *>(p);
    }
    static void describe(Term *out) {
        int i = 0;
        ((out[i++] = Term{kind_of<typename Terms::type>::value, Terms::write}), ...);
    }
};

// Bound world resources for the duration of a call. get<I>() is T& for Write
// terms and const T& for Read terms. Values persist between calls and steps.
template<class... Terms>
class Res {
    static_assert(sizeof...(Terms) >= 1 && sizeof...(Terms) <= MAX_TERMS, "1 to 8 resource terms");
    static_assert((valid_term<Terms>() && ...), "Resource terms must be Read<T> or Write<T> of int32_t, int64_t, float, Vec2 or Vec3");
    Bytes *const *values_;
public:
    static constexpr int count = int(sizeof...(Terms));
    explicit Res(Bytes *const *values) : values_(values) {}
    template<size_t I> auto &get() const {
        using TermI = std::tuple_element_t<I, std::tuple<Terms...>>;
        using T = typename TermI::type;
        if constexpr (TermI::write) return *reinterpret_cast<T *>(values_[I]);
        else return *reinterpret_cast<const T *>(values_[I]);
    }
    static void describe(Term *out) {
        int i = 0;
        ((out[i++] = Term{kind_of<typename Terms::type>::value, Terms::write}), ...);
    }
};

using ErasedFn = void (*)();
struct Kernel {
    const char *name = nullptr;
    Term terms[MAX_TERMS]{};
    int term_count = 0;
    int param_count = 0;
    int grid_count = 0;
    bool takes_grids = false;
    Term resources[MAX_TERMS]{};
    int resource_count = 0;
    ErasedFn fn = nullptr;
    void (*invoke)(ErasedFn, const Block &, const int *, float, Params, Grids, Bytes *const *) = nullptr;
    bool enabled = true;
};

// Fixed-capacity, allocation-free table of kernels shared by the library.
// Static initialization order across files is unspecified, so a name that is
// registered twice must not resolve to whichever came first: every kernel with
// that name is disabled and the clash is recorded for reporting at load.
class Registry {
    struct Issue { const char *name; Problem problem; };
    Kernel items_[MAX_KERNELS];
    Issue issues_[MAX_PROBLEMS]{};
    int count_ = 0;
    int issue_count_ = 0;
    int rejected_ = 0;
    int index_of(const char *name) const {
        for (int i = 0; i < count_; ++i)
            if (std::strcmp(items_[i].name, name) == 0) return i;
        return -1;
    }
    void note(const char *name, Problem problem) {
        ++rejected_;
        for (int i = 0; i < issue_count_; ++i)
            if (issues_[i].name && name && std::strcmp(issues_[i].name, name) == 0) {
                if (problem == DUPLICATE_NAME) issues_[i].problem = problem;
                return;
            }
        if (issue_count_ < MAX_PROBLEMS) issues_[issue_count_++] = Issue{name, problem};
    }
public:
    static Registry &get() {
        static Registry registry;
        return registry;
    }
    int add(const Kernel &k) {
        if (!k.name || !*k.name) { note(nullptr, EMPTY_NAME); return -1; }
        if (std::strlen(k.name) > MAX_NAME) { note(k.name, LONG_NAME); return -1; }
        // A name clashes with any earlier registration, accepted or not, so the
        // outcome does not depend on which file's constructors run first.
        int existing = index_of(k.name);
        if (existing >= 0 || problem_of(k.name) != NO_PROBLEM) {
            if (existing >= 0) items_[existing].enabled = false;
            note(k.name, DUPLICATE_NAME);
            return -1;
        }
        if (k.param_count < 0 || k.param_count > MAX_PARAMS) { note(k.name, BAD_PARAMS); return -1; }
        if (k.grid_count < 0 || k.grid_count > MAX_KERNEL_GRIDS || (k.grid_count && !k.takes_grids)) {
            note(k.name, BAD_GRIDS);
            return -1;
        }
        if (count_ == MAX_KERNELS) { note(k.name, REGISTRY_FULL); return -1; }
        items_[count_] = k;
        items_[count_].enabled = true;
        return count_++;
    }
    // Enabled kernels only.
    int find(const char *name) const {
        int i = index_of(name);
        return i >= 0 && items_[i].enabled ? i : -1;
    }
    const Kernel *at(int64_t id) const {
        return id >= 0 && id < count_ && items_[id].enabled ? &items_[id] : nullptr;
    }
    // Slots including disabled kernels; at() is null for those.
    int size() const { return count_; }
    // Failed registrations, counting every attempt.
    int rejected() const { return rejected_; }
    // Distinct problems for reporting, first MAX_PROBLEMS only. name may be null.
    int problems() const { return issue_count_; }
    const char *problem_name(int i) const { return i >= 0 && i < issue_count_ ? issues_[i].name : nullptr; }
    Problem problem(int i) const { return i >= 0 && i < issue_count_ ? issues_[i].problem : NO_PROBLEM; }
    Problem problem_of(const char *name) const {
        for (int i = 0; i < issue_count_; ++i)
            if (issues_[i].name && std::strcmp(issues_[i].name, name) == 0) return issues_[i].problem;
        return NO_PROBLEM;
    }
};

template<class F> struct kernel_traits : kernel_traits<decltype(&F::operator())> {};
// Optional trailing arguments after Params: Grids, then Res<...>.
template<class... Extra> struct extras { static constexpr bool valid = false; };
template<> struct extras<> { static constexpr bool valid = true, grids = false; using res = void; };
template<> struct extras<Grids> { static constexpr bool valid = true, grids = true; using res = void; };
template<class... Us> struct extras<Res<Us...>> { static constexpr bool valid = true, grids = false; using res = Res<Us...>; };
template<class... Us> struct extras<Grids, Res<Us...>> { static constexpr bool valid = true, grids = true; using res = Res<Us...>; };
template<class... Ts, class... Extra> struct kernel_traits<void (*)(Rows<Ts...>, float, Params, Extra...)> : extras<Extra...> {
    using rows = Rows<Ts...>;
    using pointer = void (*)(Rows<Ts...>, float, Params, Extra...);
};
template<class C, class... Ts, class... Extra> struct kernel_traits<void (C::*)(Rows<Ts...>, float, Params, Extra...) const>
    : kernel_traits<void (*)(Rows<Ts...>, float, Params, Extra...)> {};

// Registers a kernel when constructed. Use one static instance per kernel.
// grid_count (0 to 4) needs a kernel that takes Grids as its fourth argument.
struct Registrar {
    int id;
    template<class F> Registrar(const char *name, F fn, int param_count = 0, int grid_count = 0) {
        using Traits = kernel_traits<F>;
        using R = typename Traits::rows;
        using P = typename Traits::pointer;
        using ResT = typename Traits::res;
        static_assert(Traits::valid, "Kernel arguments: Rows, float, Params, then optionally Grids, then optionally Res<...>");
        P pointer = fn; // Captureless lambdas and plain functions only.
        Kernel k;
        k.name = name;
        R::describe(k.terms);
        k.term_count = R::count;
        k.param_count = param_count;
        k.grid_count = grid_count;
        k.takes_grids = Traits::grids;
        if constexpr (!std::is_void_v<ResT>) {
            ResT::describe(k.resources);
            k.resource_count = ResT::count;
        }
        k.fn = reinterpret_cast<ErasedFn>(pointer);
        k.invoke = [](ErasedFn f, const Block &b, const int *fields, float dt, Params p, Grids g, Bytes *const *res) {
            auto call = reinterpret_cast<P>(f);
            if constexpr (std::is_void_v<ResT>) {
                if constexpr (Traits::grids) call(R(b, fields), dt, p, g);
                else call(R(b, fields), dt, p);
            } else {
                if constexpr (Traits::grids) call(R(b, fields), dt, p, g, ResT(res));
                else call(R(b, fields), dt, p, ResT(res));
            }
        };
        id = Registry::get().add(k);
    }
};

// Bridge encoding of a term-to-column binding: 6 bits per field, count in bits 48-51.
inline int64_t encode_fields(const int *fields, int n) {
    int64_t code = int64_t(n) << 48;
    for (int j = 0; j < n; ++j) code |= int64_t(fields[j] & 63) << (6 * j);
    return code;
}
inline int decode_fields(int64_t code, int *fields) {
    if (code < 0 || (code >> 52)) return -1;
    int n = int((code >> 48) & 15);
    if (n > MAX_TERMS) return -1;
    for (int j = 0; j < n; ++j) fields[j] = int((code >> (6 * j)) & 63);
    return n;
}

// Bridge encoding of grid bindings: 8 bits per grid index, count in bits 32-35.
inline int64_t encode_grids(const int *grids, int n) {
    int64_t code = int64_t(n) << 32;
    for (int j = 0; j < n; ++j) code |= int64_t(grids[j] & 255) << (8 * j);
    return code;
}
inline int decode_grids(int64_t code, int *grids) {
    if (code < 0 || (code >> 36)) return -1;
    int n = int((code >> 32) & 15);
    if (n > MAX_KERNEL_GRIDS) return -1;
    for (int j = 0; j < n; ++j) grids[j] = int((code >> (8 * j)) & 255);
    return n;
}

// Validates the binding, then calls the kernel once per nonempty matching table.
// Columns join the required set. Returns false without running on any mismatch.
// Every bound grid must be configured over this world and built. resources
// lists world resource indices, one per Res term, in order and distinct.
inline bool run_native(World &world, int64_t id, const int *fields, int n, Mask required,
                       Mask exclude, float dt, Params params, Grids grids = {},
                       const int *resources = nullptr, int resource_count = 0) {
    const Kernel *k = Registry::get().at(id);
    if (!k || n != k->term_count || params.count != size_t(k->param_count) ||
        (params.count && !params.data) || grids.count != k->grid_count || (grids.count && !grids.items))
        return false;
    for (int j = 0; j < grids.count; ++j)
        if (!grids.items[j] || !grids.items[j]->built()) return false;
    if (resource_count != k->resource_count || (resource_count && !resources)) return false;
    Bytes *values[MAX_TERMS]{};
    for (int j = 0; j < resource_count; ++j) {
        if (world.resource_kind(resources[j]) != k->resources[j].kind) return false;
        for (int i = 0; i < j; ++i) if (resources[i] == resources[j]) return false;
        values[j] = world.resource(resources[j]);
    }
    Mask columns = 0;
    for (int j = 0; j < n; ++j) {
        if (world.kind(fields[j]) != k->terms[j].kind || (columns & bit(fields[j]))) return false;
        columns |= bit(fields[j]);
    }
    if (!world.valid(required | exclude) || ((required | columns) & exclude)) return false;
    world.visit(required | columns, exclude, columns,
                [&](const Block &b) { k->invoke(k->fn, b, fields, dt, params, grids, values); });
    return true;
}

} // namespace sim
