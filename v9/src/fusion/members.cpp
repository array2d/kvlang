#include "analysis.hpp"
#include <ranges>
#include <rwkernel_argument.h>

namespace v9 {
static std::optional<uint64_t> integerIndex(std::string_view group, std::string_view path) {
    if (!path.starts_with(group)) return {};
    path.remove_prefix(group.size() - group.ends_with('/'));
    if (!path.starts_with('/')) return {};
    uint8_t binary[32];
    uint64_t length, count;
    kvspace_segment_t member;
    if (kvspaceKeyEncode(path.data(), path.size(), nullptr, KVSPACE_TEXT_STRICT, binary, sizeof binary, &length) ||
        kvspaceKeyDecode(binary, length, nullptr, KVSPACE_KEY_BINARY, &member, 1, &count) || count != 1 ||
        member.directory || member.type != KVSPACE_INT64)
        return {};
    uint64_t key;
    std::memcpy(&key, member.data, sizeof key);
    return key;
}

const Operand *Function::outputGroup(const string &name) const {
    auto group = std::ranges::find(outputs, name, &Operand::name);
    return group != outputs.end() && rwkernel_group_binding(loopInput(group->type)) ? &*group : nullptr;
}

const Operand &Function::bindingSlot(const Operand &value) const {
    auto separator = value.name.find('/');
    if (separator == string::npos && !value.isMember()) return value;
    if (separator != string::npos && !value.name.starts_with('*')) ++separator;
    if (separator == value.name.size() && !value.isMember()) return value;
    auto name = value.name.substr(0, separator);
    if (auto group = outputGroup(name)) return *group;
    auto group = std::ranges::find(inputs, name, &Operand::name);
    if (group != inputs.end() && rwkernel_group_binding(loopInput(group->type))) return *group;
    auto local = localGroups.find(name);
    return local != localGroups.end() ? local->second : value;
}

void bindGroupField(const Library &library, Operand &input, const Operand &group, int column) {
    if (rwkernel_map_binding(loopInput(group.type))) {
        input.memberIndex = integerIndex(group.name, input.name);
        requireFusion(input.memberIndex.has_value(), "expected an integer member in " + input.name);
        bindScalarType(input, "int64", column);
        input.name = group.name;
        return;
    }
    auto path = input.name.substr(group.name.size() - group.name.ends_with('/'));
    auto field = group.type + path.substr(1);
    auto member = field.rfind('/') + 1;
    bool integer = std::string_view(field).substr(member).starts_with("@int64:") &&
                   rwkernel_map_binding(loopInput(library.fieldType(field.substr(0, member))));
    auto type = integer ? "int64" : library.fieldType(field);
    if (readView(type))
        requireFusion(input.type == type, "structure field requires " + type);
    else
        bindScalarType(input, type, column);
    uint64_t length;
    requireFusion(!kvspaceKeyEncode(path.data(), path.size(), nullptr, KVSPACE_TEXT_STRICT, nullptr, 0, &length),
                  "invalid field " + input.name);
    input.field.resize(length);
    requireFusion(!kvspaceKeyEncode(path.data(), path.size(), nullptr, KVSPACE_TEXT_STRICT,
                                    reinterpret_cast<uint8_t *>(input.field.data()), length, &length),
                  "cannot encode field " + input.name);
    input.name = group.name;
}

static bool integerResult(const Instruction &step) {
    if (step.writes.size() != 1) return false;
    if (step.function) return step.writes.front().type == "int64";
    return primitive(step.target) && !step.reads.empty() && step.reads.front().type == "int64" &&
           !isComparison(step.target);
}

static std::optional<std::pair<Operand, uint64_t>> constantMember(const Library &library, const Function &function,
                                                                  const Operand &value) {
    const auto &root = function.bindingSlot(value);
    if (&root == &value) return {};
    auto parent = value.name.substr(0, value.name.rfind('/') + 1);
    auto key = integerIndex(parent, value.name);
    if (!key) return {};
    Operand group = root;
    if (loopInput(root.type) == RWKERNEL_STRUCTURE_VIEW) {
        group.name = parent;
        group.type = library.fieldType(root.type + parent.substr(root.name.size() + !root.name.ends_with('/')));
    }
    if (!rwkernel_map_binding(loopInput(group.type))) return {};
    return std::pair{group, *key};
}

static std::map<string, string> foldResolvedMembers(Function &function) {
    std::map<string, string> lookups;
    if (std::ranges::none_of(function.rows, [](const auto &entry) { return entry.second.target == "kvlang/_resolvekey"; }))
        return lookups;
    std::map<string, uint32_t> singleUse;
    std::map<uint32_t, unsigned> predecessors;
    for (auto &[row, step] : function.rows) {
        auto count = [&](const Operand &value) {
            if (!value.name.starts_with('_') && !value.name.starts_with("*_")) return;
            auto [found, inserted] = singleUse.emplace(value.name, row);
            if (!inserted) found->second = 0;
        };
        for (auto &value : step.reads) count(value);
        for (auto &value : step.writes) count(value);
        for (auto next : step.successors) ++predecessors[next];
    }
    for (auto &[row, step] : std::views::reverse(function.rows)) {
        if (step.target != "kvlang/_resolvekey" || step.reads.size() != 2 || step.writes.size() != 1 ||
            step.successors.size() != 1 || !rwkernel_map_binding(loopInput(step.reads[0].type)))
            continue;
        auto &pointer = step.writes.front();
        auto next = step.successors.front();
        auto indirect = "*" + pointer.name;
        if (pointer.type != "*int64" || !pointer.name.starts_with('_') || singleUse[pointer.name] != row ||
            !singleUse[indirect] || predecessors[next] != 1)
            continue;
        auto destination = singleUse.at(indirect);
        auto &consumer = function.rows.at(destination);
        if (integerResult(consumer) && consumer.writes.front().name == indirect && consumer.successors.size() == 1) {
            while (next < destination) {
                const auto &operation = function.rows.at(next);
                if (operation.function || operation.successors.size() != 1 || operation.successors.front() != next + 1 ||
                    predecessors[next + 1] != 1 || operation.writes.size() != 1 ||
                    !operation.writes.front().name.starts_with('_') ||
                    (!primitive(operation.target) && operation.implementation != integerMemberLookup))
                    break;
                ++next;
            }
            if (next != destination) continue;
            step.implementation = integerMemberAddress;
            pointer.type = "int64";
            consumer.memberWrite = MemberWrite{pointer.name, {}};
            consumer.writes = {step.reads.front()};
            continue;
        }
        if (destination != next || consumer.reads.empty() || consumer.reads[0].name != indirect) continue;
        bool presence = (consumer.target == "_eq" || consumer.target == "_neq") && consumer.reads.size() == 2 &&
                        consumer.reads[1] == Operand{"", "*int64"};
        if (!presence && (consumer.target != "_copy" || consumer.reads.size() != 1)) continue;
        step.implementation = integerMemberLookup;
        pointer.type = presence ? "bool" : "int64";
        consumer.reads[0] = pointer;
        if (presence)
            consumer.reads[1] = {"", "bool"};
        else
            lookups.emplace(pointer.name, step.reads.front().name);
    }
    return lookups;
}

Function foldMembers(const Library &library, Function function) {
    for (auto &[row, step] : function.rows)
        if ((step.target == "map/_new" || step.target == "struct/_new") && step.writes.size() == 1 &&
            rwkernel_group_binding(loopInput(step.writes[0].type)))
            function.localGroups.emplace(step.writes.front().name, step.writes.front());
    for (auto &[row, step] : function.rows) {
        if ((step.target != "_eq" && step.target != "_neq") || step.reads.size() != 2 ||
            step.reads[1] != Operand{"", "*int64"} || step.writes.size() != 1)
            continue;
        if (auto member = constantMember(library, function, step.reads.front())) {
            step.reads = {member->first, {"", "int64", member->second}};
            step.implementation = integerMemberLookup;
        }
    }
    auto lookups = foldResolvedMembers(function);
    for (auto &[row, step] : function.rows) {
        if (!step.memberWrite) {
            if (!integerResult(step)) continue;
            auto member = constantMember(library, function, step.writes.front());
            if (!member) continue;
            step.memberWrite = MemberWrite{member->second, {}};
            step.writes.front() = member->first;
        }
        const auto &destination = step.writes.front().name;
        for (const auto &source : step.reads) {
            auto lookup = lookups.find(source.name);
            if (lookup != lookups.end() && lookup->second == destination)
                step.memberWrite->sources.emplace_back(source.name);
            else if (auto key = integerIndex(destination, source.name))
                step.memberWrite->sources.emplace_back(*key);
        }
    }
    return function;
}
}
