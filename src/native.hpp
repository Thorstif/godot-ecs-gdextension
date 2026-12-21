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
// A last Commands<...> argument records deferred commands and events, applied
// at the end of the step (see commands.hpp). Its slots are typed:
//
//     [](sim::Rows<sim::Read<float>, sim::Read<sim::Vec2>> rows, float, sim::Params,
//        sim::Commands<sim::Spawn<sim::Vec2>, sim::Event<sim::Vec2>> cmd) {
//         auto hp = rows.col<0>();
//         auto pos = rows.col<1>();
//         for (size_t i = 0; i < rows.size(); ++i)
//             if (hp[i] <= 0) {
//                 cmd.spawn<0>(pos[i]);   // A prefab, with its first bound column set.
//                 cmd.emit<1>(pos[i]);    // A row on an event channel.
//                 cmd.destroy(rows.ids()[i]);
//             }
//     }
//
// A Lookup<...> argument reads value columns of other entities by token, for
// example a target's position from an I64 reference column. Reads see the
// world as earlier systems in this step left it; a kernel cannot look up a
// column it writes (keep a previous-value column for that):
//
//     [](sim::Rows<sim::Write<sim::Vec2>, sim::Read<int64_t>> rows, float, sim::Params,
//        sim::Lookup<sim::Read<sim::Vec2>> other) {
//         auto aim = rows.col<0>();
//         auto target = rows.col<1>();
//         for (size_t i = 0; i < rows.size(); ++i)
//             if (!other.get<0>(target[i], aim[i])) aim[i] = sim::Vec2{0, 0};
//     }
//
// Accepted signatures: (Rows, float, Params), then optionally Grids, then
// optionally Res<...>, then optionally Lookup<...>, then optionally
// Commands<...>, in that order.
#include "world.hpp"
#include "grid.hpp"
#include "commands.hpp"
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

// Eight 6-bit field indices plus a 4-bit count fit one int64 bridge argument (MAX_TERMS).
constexpr int MAX_KERNELS = 256;
constexpr int MAX_PARAMS = 64;
constexpr int MAX_PROBLEMS = MAX_KERNELS;
constexpr size_t MAX_NAME = 127; // UTF-8 bytes; the bridge looks names up in a 128-byte buffer.
constexpr int MAX_KERNEL_GRIDS = 4;

// Why a registration failed. A duplicate name disables every kernel with that name.
enum Problem { NO_PROBLEM, DUPLICATE_NAME, BAD_PARAMS, REGISTRY_FULL, EMPTY_NAME, LONG_NAME, BAD_GRIDS, PROBLEM_COUNT };

// Completes "native kernel '<name>' ..." in load-time reports. Every Problem has
// its own text; anything else gets a generic one.
inline const char *problem_text(int problem) {
    switch (problem) {
    case DUPLICATE_NAME: return "is registered more than once, so every definition is disabled";
    case BAD_PARAMS: return "declares more than 64 parameters";
    case REGISTRY_FULL: return "does not fit in the registry (256 kernels)";
    case EMPTY_NAME: return "has an empty name";
    case LONG_NAME: return "is longer than 127 bytes";
    case BAD_GRIDS: return "declares an invalid grid count (up to 4, and only with a Grids argument)";
    default: return "was rejected";
    }
}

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

// Read-only access to value columns of any live entity, bound like Rows terms
// (Read<T> only). get<I>(id, out) copies the I-th bound column of id into out
// and returns true; false, leaving out unchanged, if id is stale, of another
// world or lacks the column. Valid only during the call.
template<class... Terms>
class Lookup {
    static_assert(sizeof...(Terms) >= 1 && sizeof...(Terms) <= MAX_TERMS, "1 to 8 lookup terms");
    static_assert((valid_term<Terms>() && ...), "Lookup terms must be Read<T> of int32_t, int64_t, float, Vec2 or Vec3");
    static_assert((!Terms::write && ...), "Lookup terms are read-only");
    const World *world_;
    const int *fields_;
public:
    static constexpr int count = int(sizeof...(Terms));
    Lookup(const World *world, const int *fields) : world_(world), fields_(fields) {}
    template<size_t I> bool get(Id id, typename std::tuple_element_t<I, std::tuple<Terms...>>::type &out) const {
        const Bytes *value = world_->find(id, fields_[I]);
        if (value) std::memcpy(&out, value, sizeof out); // The binding checked the kind.
        return value != nullptr;
    }
    static void describe(Term *out) {
        int i = 0;
        ((out[i++] = Term{kind_of<typename Terms::type>::value, false}), ...);
    }
};
// What a Lookup argument is bound to for one call.
struct LookupBinding {
    const World *world = nullptr;
    const int *fields = nullptr;
};

// Command slot types for Commands<...>. The script binds each slot in order.
struct SlotDecl {
    int kind = NO_SLOT;
    int count = 0;
    int kinds[MAX_TERMS]{};
};
template<class T, class A> inline void pack_one(Bytes *&out, const A &a) {
    const T v = T(a);
    std::memcpy(out, &v, sizeof(T));
    out += sizeof(T);
}
template<class... Ts> struct value_slot {
    static_assert(sizeof...(Ts) <= MAX_TERMS, "At most 8 values");
    static_assert(((kind_of<Ts>::value > TAG) && ... && true), "Values are int32_t, int64_t, float, Vec2 or Vec3");
    static constexpr int count = int(sizeof...(Ts));
    template<class... A> static void pack(Bytes *&out, const A &...a) {
        (pack_one<Ts>(out, a), ...);
        (void)out;
    }
    static void describe_values(SlotDecl &d) {
        int i = 0;
        ((d.kinds[i++] = kind_of<Ts>::value), ...);
        (void)i; (void)d;
    }
};
// Spawns a prefab; the values fill the columns bound to this slot, in order.
template<class... Ts> struct Spawn : value_slot<Ts...> {
    static constexpr int slot = SPAWN_SLOT;
    static void describe(SlotDecl &d) { d.kind = slot; d.count = int(sizeof...(Ts)); value_slot<Ts...>::describe_values(d); }
};
// Emits a row on an event channel with these field types, in order.
template<class... Ts> struct Event : value_slot<Ts...> {
    static_assert(sizeof...(Ts) >= 1, "An event has at least one field");
    static constexpr int slot = EVENT_SLOT;
    static void describe(SlotDecl &d) { d.kind = slot; d.count = int(sizeof...(Ts)); value_slot<Ts...>::describe_values(d); }
};
// Adds or removes a TAG column.
struct Tag {
    static constexpr int slot = TAG_SLOT;
    static constexpr int count = 0;
    static void describe(SlotDecl &d) { d.kind = slot; d.count = 0; }
};
// Sets or adds to a value column of any live entity that has it.
template<class T> struct Field {
    static_assert(kind_of<T>::value > TAG, "Field is int32_t, int64_t, float, Vec2 or Vec3");
    using type = T;
    static constexpr int slot = FIELD_SLOT;
    static constexpr int count = 1;
    static void describe(SlotDecl &d) { d.kind = slot; d.count = 1; d.kinds[0] = kind_of<T>::value; }
};

// Records deferred commands for the duration of a call. Slot I is the I-th
// type in the list. Recorded commands apply at the end of the step, in order;
// commands on entities that died or lack the field by then are skipped.
template<class... Slots>
class Commands {
    static_assert(sizeof...(Slots) <= MAX_COMMAND_SLOTS, "At most 8 command slots");
    CommandState *state_;
    int base_;
    template<size_t I> using slot_t = std::tuple_element_t<I, std::tuple<Slots...>>;
    uint32_t global(size_t i) const { return uint32_t(base_ + int(i)); }
public:
    static constexpr int count = int(sizeof...(Slots));
    Commands(CommandState *state, int base) : state_(state), base_(base) {}
    static void describe(SlotDecl *out) {
        int i = 0;
        (Slots::describe(out[i++]), ...);
        (void)i; (void)out;
    }
    // Destroys the entity at the end of the step, if it is still alive.
    void destroy(Id id) const { state_->record(CMD_DESTROY, UINT32_MAX, id, nullptr, 0); }
    template<size_t I, class... A> void spawn(const A &...values) const {
        using S = slot_t<I>;
        static_assert(S::slot == SPAWN_SLOT, "This slot is not a Spawn");
        static_assert(sizeof...(A) == size_t(S::count), "One value per Spawn type");
        Bytes buf[MAX_TERMS * 12];
        Bytes *out = buf;
        S::pack(out, values...);
        state_->record(CMD_SPAWN, global(I), 0, buf, size_t(out - buf));
    }
    template<size_t I, class... A> void emit(const A &...values) const {
        using S = slot_t<I>;
        static_assert(S::slot == EVENT_SLOT, "This slot is not an Event");
        static_assert(sizeof...(A) == size_t(S::count), "One value per Event type");
        Bytes buf[MAX_TERMS * 12];
        Bytes *out = buf;
        S::pack(out, values...);
        state_->emit(state_->slots[global(I)].target, buf);
    }
    template<size_t I> void tag(Id id) const {
        static_assert(slot_t<I>::slot == TAG_SLOT, "This slot is not a Tag");
        state_->record(CMD_TAG, global(I), id, nullptr, 0);
    }
    template<size_t I> void untag(Id id) const {
        static_assert(slot_t<I>::slot == TAG_SLOT, "This slot is not a Tag");
        state_->record(CMD_UNTAG, global(I), id, nullptr, 0);
    }
    template<size_t I, class V> void set(Id id, const V &value) const {
        using S = slot_t<I>;
        static_assert(S::slot == FIELD_SLOT, "This slot is not a Field");
        const typename S::type v = typename S::type(value);
        state_->record(CMD_SET, global(I), id, &v, sizeof v);
    }
    // Component-wise addition at apply time; I32 and I64 wrap.
    template<size_t I, class V> void add(Id id, const V &delta) const {
        using S = slot_t<I>;
        static_assert(S::slot == FIELD_SLOT, "This slot is not a Field");
        const typename S::type v = typename S::type(delta);
        state_->record(CMD_ADD, global(I), id, &v, sizeof v);
    }
};

// Whether a bound slot fits the kernel's declaration in this world.
inline bool slot_matches(const World &w, const CommandState &state, const Slot &s, const SlotDecl &d) {
    if (s.kind != d.kind) return false;
    switch (s.kind) {
        case SPAWN_SLOT: {
            if (s.target < 0 || size_t(s.target) >= state.prefabs.size() || s.count != d.count) return false;
            const Mask m = state.prefabs[size_t(s.target)].mask;
            Mask seen = 0;
            for (int t = 0; t < s.count; ++t) {
                const int f = s.fields[t];
                if (w.kind(f) != d.kinds[t] || !(m & bit(f)) || (seen & bit(f))) return false;
                seen |= bit(f);
            }
            return true;
        }
        case EVENT_SLOT: {
            if (s.target < 0 || size_t(s.target) >= state.channels.size()) return false;
            const Channel &c = state.channels[size_t(s.target)];
            if (c.fields != d.count) return false;
            for (int t = 0; t < d.count; ++t) if (c.kinds[t] != d.kinds[t]) return false;
            return true;
        }
        case TAG_SLOT: return w.kind(s.target) == TAG;
        case FIELD_SLOT: return w.kind(s.target) == d.kinds[0];
    }
    return false;
}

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
    Term lookups[MAX_TERMS]{};
    int lookup_count = 0;
    SlotDecl commands[MAX_COMMAND_SLOTS]{};
    int command_count = 0;
    bool takes_commands = false;
    ErasedFn fn = nullptr;
    void (*invoke)(ErasedFn, const Block &, const int *, float, Params, Grids, Bytes *const *,
                   LookupBinding, CommandState *, int) = nullptr;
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
// Optional trailing arguments after Params, each at most once and in this
// order: Grids, Res<...>, Lookup<...>, Commands<...>. Stage is the position of
// the last one accepted, so a later argument cannot come before an earlier one.
struct bad_extras {
    static constexpr bool valid = false, grids = false;
    using res = void; using lookup = void; using commands = void;
};
template<int Stage, bool G, class R, class L, class C, class... Extra> struct parse_extras : bad_extras {};
template<int Stage, bool G, class R, class L, class C> struct parse_extras<Stage, G, R, L, C> {
    static constexpr bool valid = true, grids = G;
    using res = R; using lookup = L; using commands = C;
};
template<int Stage, bool G, class R, class L, class C, class... Rest>
struct parse_extras<Stage, G, R, L, C, Grids, Rest...>
    : std::conditional_t<(Stage < 1), parse_extras<1, true, R, L, C, Rest...>, bad_extras> {};
template<int Stage, bool G, class R, class L, class C, class... Us, class... Rest>
struct parse_extras<Stage, G, R, L, C, Res<Us...>, Rest...>
    : std::conditional_t<(Stage < 2), parse_extras<2, G, Res<Us...>, L, C, Rest...>, bad_extras> {};
template<int Stage, bool G, class R, class L, class C, class... Us, class... Rest>
struct parse_extras<Stage, G, R, L, C, Lookup<Us...>, Rest...>
    : std::conditional_t<(Stage < 3), parse_extras<3, G, R, Lookup<Us...>, C, Rest...>, bad_extras> {};
template<int Stage, bool G, class R, class L, class C, class... Us, class... Rest>
struct parse_extras<Stage, G, R, L, C, Commands<Us...>, Rest...>
    : std::conditional_t<(Stage < 4), parse_extras<4, G, R, L, Commands<Us...>, Rest...>, bad_extras> {};
template<class... Extra> using extras = parse_extras<0, false, void, void, void, Extra...>;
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
        using LookT = typename Traits::lookup;
        using CmdT = typename Traits::commands;
        static_assert(Traits::valid, "Kernel arguments: Rows, float, Params, then optionally Grids, Res<...>, Lookup<...> and Commands<...>, in that order");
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
        if constexpr (!std::is_void_v<LookT>) {
            LookT::describe(k.lookups);
            k.lookup_count = LookT::count;
        }
        if constexpr (!std::is_void_v<CmdT>) {
            CmdT::describe(k.commands);
            k.command_count = CmdT::count;
            k.takes_commands = true;
        }
        k.fn = reinterpret_cast<ErasedFn>(pointer);
        k.invoke = [](ErasedFn f, const Block &b, const int *fields, float dt, Params p, Grids g, Bytes *const *res,
                      LookupBinding look, CommandState *state, int base) {
            auto call = reinterpret_cast<P>(f);
            // Each optional argument is passed only when the kernel takes it.
            auto with_commands = [&](auto &&...head) {
                if constexpr (std::is_void_v<CmdT>) call(head...);
                else call(head..., CmdT(state, base));
            };
            auto with_lookup = [&](auto &&...head) {
                if constexpr (std::is_void_v<LookT>) with_commands(head...);
                else with_commands(head..., LookT(look.world, look.fields));
            };
            auto with_res = [&](auto &&...head) {
                if constexpr (std::is_void_v<ResT>) with_lookup(head...);
                else with_lookup(head..., ResT(res));
            };
            if constexpr (Traits::grids) with_res(R(b, fields), dt, p, g);
            else with_res(R(b, fields), dt, p);
            (void)g; (void)res; (void)look; (void)state; (void)base;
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
// A kernel that takes Commands needs state and its slots bound at
// state.slots[command_base ...], one per declared slot. lookups lists one
// value column per Lookup term, of its kind and none of them a column this
// binding writes. rows, when given, receives the number of rows visited.
inline bool run_native(World &world, int64_t id, const int *fields, int n, Mask required,
                       Mask exclude, float dt, Params params, Grids grids = {},
                       const int *resources = nullptr, int resource_count = 0,
                       CommandState *commands = nullptr, int command_base = 0, int command_count = 0,
                       size_t *rows = nullptr, const int *lookups = nullptr, int lookup_count = 0) {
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
    if (command_count != k->command_count || (k->takes_commands && !commands) || command_base < 0) return false;
    for (int j = 0; j < command_count; ++j) {
        const size_t s = size_t(command_base) + size_t(j);
        if (s >= commands->slots.size() || !slot_matches(world, *commands, commands->slots[s], k->commands[j])) return false;
    }
    Mask columns = 0, written = 0;
    for (int j = 0; j < n; ++j) {
        if (world.kind(fields[j]) != k->terms[j].kind || (columns & bit(fields[j]))) return false;
        columns |= bit(fields[j]);
        if (k->terms[j].write) written |= bit(fields[j]);
    }
    if (lookup_count != k->lookup_count || (lookup_count && !lookups)) return false;
    for (int j = 0; j < lookup_count; ++j)
        if (world.kind(lookups[j]) != k->lookups[j].kind || (written & bit(lookups[j]))) return false;
    if (!world.valid(required | exclude) || ((required | columns) & exclude)) return false;
    const LookupBinding look{&world, lookups};
    size_t visited = 0;
    world.visit(required | columns, exclude, columns, [&](const Block &b) {
        visited += b.count;
        k->invoke(k->fn, b, fields, dt, params, grids, values, look, commands, command_base);
    });
    if (rows) *rows = visited;
    return true;
}

} // namespace sim
