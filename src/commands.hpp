#pragma once
// Deferred structural commands and typed events recorded by native kernels.
//
// During a step, kernels record commands (spawn a prefab, destroy, add or
// remove a tag, set or add to another entity's field) and emit event rows.
// Nothing changes the world until apply(), which the step calls after its
// systems and after the script command log, replaying records in the order
// they were made. Commands that target an entity that is no longer alive, or
// that lacks the field, are skipped: two projectiles may well hit the same
// ship in one step. Event rows become readable once the step completes.
#include "world.hpp"
#include <array>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

namespace sim {

constexpr int MAX_COMMAND_SLOTS = 8;    // Per kernel.
constexpr int MAX_BOUND_SLOTS = 65535;  // Per world, across all bindings.
constexpr int MAX_PREFABS = 1024;
constexpr int MAX_CHANNELS = 256;

// What a kernel's command slot refers to.
enum SlotKind { NO_SLOT, SPAWN_SLOT, EVENT_SLOT, TAG_SLOT, FIELD_SLOT };
enum CommandOp : uint16_t { CMD_SPAWN = 1, CMD_DESTROY, CMD_TAG, CMD_UNTAG, CMD_SET, CMD_ADD };

// A spawn template: its signature and the values it starts with.
struct Prefab {
    Mask mask = 0;
    std::vector<std::pair<int, std::array<Bytes, 16>>> values;
};

// An event channel: typed fields, rows recorded this step and rows readable
// from the last completed step.
struct Channel {
    int fields = 0;
    int kinds[MAX_TERMS]{};
    std::vector<Bytes> pending[MAX_TERMS];
    std::vector<Bytes> ready[MAX_TERMS];
    size_t pending_rows = 0;
    size_t ready_rows = 0;
};

// One bound slot: for SPAWN_SLOT, target is a prefab and fields are the
// columns the kernel provides; EVENT_SLOT a channel; TAG_SLOT a TAG field;
// FIELD_SLOT a value field.
struct Slot {
    int kind = NO_SLOT;
    int target = -1;
    int count = 0;
    int fields[MAX_TERMS]{};
};

class CommandState {
    struct Record {
        uint32_t slot;
        uint16_t op;
        uint16_t bytes;
        Id id;
    };
    std::vector<Bytes> log_;
    size_t records_ = 0;   // Commands plus event rows this step.
    size_t spawns_ = 0;
    bool overflow_ = false;

    static void add_value(int kind, Bytes *dst, const Bytes *delta) {
        switch (kind) {
            case I32: {
                uint32_t a, b;
                std::memcpy(&a, dst, 4); std::memcpy(&b, delta, 4);
                a += b; // Wraps, like the script side's 32-bit storage.
                std::memcpy(dst, &a, 4);
                break;
            }
            case I64: {
                uint64_t a, b;
                std::memcpy(&a, dst, 8); std::memcpy(&b, delta, 8);
                a += b;
                std::memcpy(dst, &a, 8);
                break;
            }
            default: {
                const size_t n = width[kind] / 4;
                float a[3], b[3];
                std::memcpy(a, dst, width[kind]); std::memcpy(b, delta, width[kind]);
                for (size_t i = 0; i < n; ++i) a[i] = a[i] + b[i];
                std::memcpy(dst, a, width[kind]);
            }
        }
    }

public:
    std::vector<Prefab> prefabs;
    std::vector<Channel> channels;
    std::vector<Slot> slots;
    size_t limit = 1000000; // Records per step; beyond it the step fails.

    bool overflowed() const { return overflow_; }
    size_t spawns() const { return spawns_; }
    size_t records() const { return records_; }

    // Forgets everything recorded this step; ready events stay readable.
    void discard() {
        log_.clear();
        records_ = 0;
        spawns_ = 0;
        overflow_ = false;
        for (auto &c : channels) {
            for (int f = 0; f < c.fields; ++f) c.pending[f].clear();
            c.pending_rows = 0;
        }
    }

    // False once the per-step limit is reached; the record is dropped.
    bool admit() {
        if (records_ >= limit) {
            overflow_ = true;
            return false;
        }
        ++records_;
        return true;
    }
    void record(CommandOp op, uint32_t slot, Id id, const void *payload, size_t bytes) {
        if (!admit()) return;
        Record r{slot, op, uint16_t(bytes), id};
        const size_t at = log_.size();
        log_.resize(at + sizeof(Record) + bytes);
        std::memcpy(log_.data() + at, &r, sizeof(Record));
        if (bytes) std::memcpy(log_.data() + at + sizeof(Record), payload, bytes);
        if (op == CMD_SPAWN) ++spawns_;
    }
    // values: the channel's fields packed back to back.
    void emit(int channel, const Bytes *values) {
        if (!admit()) return;
        Channel &c = channels[size_t(channel)];
        for (int f = 0; f < c.fields; ++f) {
            const size_t w = width[c.kinds[f]];
            c.pending[f].insert(c.pending[f].end(), values, values + w);
            values += w;
        }
        ++c.pending_rows;
    }

    // Replays this step's commands in order, publishes this step's events and
    // clears the log. The caller checks overflowed() and capacity first.
    void apply(World &w) {
        size_t at = 0;
        while (at < log_.size()) {
            Record r;
            std::memcpy(&r, log_.data() + at, sizeof(Record));
            const Bytes *payload = log_.data() + at + sizeof(Record);
            at += sizeof(Record) + r.bytes;
            const Slot *s = r.slot < slots.size() ? &slots[r.slot] : nullptr;
            switch (r.op) {
                case CMD_SPAWN: {
                    const Prefab &p = prefabs[size_t(s->target)];
                    Id id = w.spawn(p.mask);
                    if (id <= 0) break;
                    for (auto &v : p.values) w.put(id, v.first, v.second.data());
                    for (int f = 0; f < s->count; ++f) {
                        w.put(id, s->fields[f], payload);
                        payload += w.size(s->fields[f]);
                    }
                    break;
                }
                case CMD_DESTROY: w.erase(r.id); break;
                case CMD_TAG:
                case CMD_UNTAG: {
                    Mask m = w.mask(r.id);
                    if (m < 0) break;
                    w.change(r.id, r.op == CMD_TAG ? (m | bit(s->target)) : (m & ~bit(s->target)));
                    break;
                }
                case CMD_SET: w.put(r.id, s->target, payload); break;
                case CMD_ADD: {
                    alignas(8) Bytes value[16];
                    if (!w.get(r.id, s->target, value)) break;
                    add_value(w.kind(s->target), value, payload);
                    w.put(r.id, s->target, value);
                    break;
                }
            }
        }
        for (auto &c : channels) {
            for (int f = 0; f < c.fields; ++f) {
                std::swap(c.ready[f], c.pending[f]);
                c.pending[f].clear();
            }
            c.ready_rows = c.pending_rows;
            c.pending_rows = 0;
        }
        log_.clear();
        records_ = 0;
        spawns_ = 0;
        overflow_ = false;
    }
};

} // namespace sim
