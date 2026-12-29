#include "compiler.hpp"
#include <charconv>
#include <kvlangxvalue/kvlangxvalue.h>
#include <kvlangxvalue/langtype.h>
#include <ranges>
#include <rwkernel_argument.h>

namespace v9 {
uint8_t scalar(const string &type) {
    if (type == "int64") return RWKERNEL_INT64;
    if (type == "bool") return RWKERNEL_BOOL;
    if (type == "float64") return RWKERNEL_FLOAT64;
    return 0;
}

uint8_t loopInput(const string &type) {
    if (type == "[]char/utf32") return RWKERNEL_UTF32_VIEW;
    if (type.starts_with("/lib/") && type.ends_with('/')) return RWKERNEL_STRUCTURE_VIEW;
    if (type == "'int64'int64") return RWKERNEL_INTEGER_MAP;
    if (type == "'[int64]'int64") return RWKERNEL_POSITION_MAP;
    if (type.starts_with('[') && (type.ends_with("]int64") || type.ends_with("]float64")))
        return RWKERNEL_READ_ARRAY;
    return scalar(type);
}

bool readView(const string &type) {
    return rwkernel_read_view(loopInput(type));
}

static bool comparison(const string &name) {
    return name == "_eq" || name == "_neq" || name == "_lt" || name == "_le" || name == "_gt" || name == "_ge";
}

bool primitive(const string &name) {
    static const std::set<string> operations{"_copy",   "_neg", "_not", "_add",    "_sub",    "_mul",
                                             "_div",    "_mod", "_and", "_or",     "_bitand", "_bitor",
                                             "_bitxor", "_shl", "_shr", "_branch", "_goto", "_return", "_isnullptr"};
    return operations.contains(name) || comparison(name);
}

static bool accepts(const string &allowed, const string &type) {
    return ("|" + allowed + "|").find("|" + type + "|") != string::npos;
}

static void require(bool valid, const string &reason) {
    if (!valid) throw Unsupported(reason);
}

static void typed(Operand &operand, const string &expected, int column = 0) {
    if (!operand.type.empty() && operand.type != expected)
        throw Failure("expected " + expected + ", got " + operand.type, "type-mismatch", {}, column);
    operand.type = expected;
    if (!scalar(expected)) {
        Unsupported failure(expected.empty() ? "cannot resolve type of " + operand.name : "unsupported scalar " + expected);
        failure.column = column;
        throw failure;
    }
}

uint8_t argumentMask(const string &type) {
    uint8_t mask = 0;
    size_t start = 0;
    for (;;) {
        auto end = type.find('|', start);
        auto member = type.substr(start, end - start);
        auto tag = member == "[]char/utf32" ? int(RWKERNEL_UTF32)
                 : member == "[]char/utf8"  ? int(RWKERNEL_UTF8)
                 : member == "[]char/ascii" ? int(RWKERNEL_ASCII)
                                            : scalar(member);
        require(tag && !(mask & tag), "invalid scalar declaration " + type);
        mask |= tag;
        if (end == string::npos) return mask;
        start = end + 1;
    }
}

static void requireCompute(const Library &library, const string &name) {
    auto target = library.implementationTarget(name);
    if (target.empty() && library.find("/lib/" + name))
        throw Unsupported("no C implementation of " + name + " for " RWKERNEL_CPU_ARCHITECTURE,
                          "/lib/" + name, "unsupported-architecture");
    if (target.empty())
        throw Unsupported("unsupported rwkernel " + name + ". No C implementation registered in /lib/" + name,
                          {}, "missing-rwkernel");
    if (target != "compute")
        throw Unsupported("unsupported rwkernel " + name + " (" + target + " execution requires the runtime)",
                          {}, "runtime-dispatch");
}

static Implementation readImplementation(const Library &library, Kernel &kernel, const string &name) {
    if (!kernel.standalone()) library.requireNative(name);
    requireCompute(library, name);
    string base = "/lib/" + name;
    string dependency = library.implementation(name);
    string prefix = "/lib/" + dependency;
    auto time = library.ctime(dependency);
    string compiler = library.text(prefix + "/compiler");
    require(compiler == "clang", "cannot fuse C with " + compiler);
    auto signature = library.text(base, "def rwkernel");
    require(signature.size() == 5 && signature.substr(2) == string("\1\0\0", 3),
            base + ": expected fixed inputs and one scalar output");
    unsigned count = uint8_t(signature[0]) | (uint8_t(signature[1]) << 8);
    Implementation entry{name, library.parameter(base, 1), library.sources(name), {}, {}};
    argumentMask(entry.result);
    entry.unionResult = entry.result.contains('|');
    for (unsigned i = 1; i <= count; ++i) {
        auto type = library.parameter(base, -int(i));
        argumentMask(type);
        entry.unions.push_back(type.contains('|'));
        entry.inputs.push_back(std::move(type));
    }
    if (std::ranges::none_of(kernel.sources, [&](const auto &item) { return item.first == dependency; }))
        kernel.sources.emplace_back(dependency, time);
    return entry;
}

static string implementation(const Library &library, Kernel &kernel, Instruction &step) {
    vector<string> types;
    for (auto &input : step.reads) types.push_back(input.type);
    for (auto &entry : kernel.implementations) {
        if (entry.name == step.target && entry.inputs == types &&
            (!entry.unionResult || entry.result == step.writes.front().type)) {
            step.implementation = "implementation" + to_string(&entry - kernel.implementations.data());
            return entry.result;
        }
    }
    auto entry = readImplementation(library, kernel, step.target);
    if (entry.unionResult) {
        const auto &output = step.writes.front().type;
        require(scalar(output) && accepts(entry.result, output), "expected one scalar result from " + entry.result);
        entry.result = output;
    }
    require(scalar(entry.result), "unsupported scalar " + entry.result);
    entry.inputs = std::move(types);
    step.implementation = "implementation" + to_string(kernel.implementations.size());
    kernel.implementations.push_back(std::move(entry));
    return kernel.implementations.back().result;
}

static void arrayAccess(const Library &library, Kernel &kernel, Instruction &step) {
    string base = "/lib/" + step.target;
    bool write = step.target == "compactarray/_set";
    auto &array = write ? step.writes.front() : step.reads.front();
    const auto &type = array.type;
    require(loopInput(type) == RWKERNEL_READ_ARRAY && !array.name.empty(), "expected a compact array");
    auto end = type.data() + type.find(']');
    string element(end + 1);
    require(library.implementationTarget(step.target) == "slot", "expected array slot kernel");
    auto signature = library.text(base, "def rwkernel");
    auto input = library.parameter(base, -1);
    auto output = library.parameter(base, 1);
    library.bindBuiltin(kernel, step.target);
    if (step.target == "compactarray/_shape") {
        auto &dimensions = step.writes.front();
        require(step.reads.size() == 1 && signature == string("\1\0\1\0\0", 5) &&
                    accepts(input, "[+]" + element) && output == "[]int64", "invalid array shape signature");
        require(!dimensions.name.empty() && !dimensions.name.starts_with('*') && dimensions.type == output,
                "shape requires a local []int64 result");
        return;
    }
    if (step.target == "compactarray/_numel") {
        require(step.reads.size() == 1 && signature == string("\1\0\1\0\0", 5) &&
                    accepts(input, "[+]" + element) && output == "int64", "invalid array count signature");
        typed(step.writes.front(), output);
        return;
    }
    auto cursor = type.data() + 1;
    bool variableRank = type.starts_with("[+]");
    if (variableRank) cursor = end;
    uint64_t bytes = 8;
    while (cursor != end) {
        uint32_t width;
        auto [next, error] = std::from_chars(cursor, end, width);
        require(error == std::errc() && bytes * width <= UINT32_MAX, "invalid dimension " + type);
        bytes *= width;
        step.dimensions.push_back(width);
        if (next == end) break;
        require(*next == ',' && next + 1 < end, "invalid shape " + type);
        cursor = next + 1;
    }
    auto rank = variableRank ? step.reads.size() - 1 : step.dimensions.empty() ? 1 : step.dimensions.size();
    require(rank && rank <= KVLANG_XVALUE_COMPACT_MAX_AXES && step.reads.size() == 1 + rank, "wrong array rank");
    if (write) {
        auto &outputs = kernel.functions.front().outputs;
        auto destination = std::ranges::find(outputs, array.name, &Operand::name);
        require(destination != outputs.end() && (array.isMember() || destination->type == array.type),
                "unbound array destination");
        require(signature == string("\1\0\1\0\1", 5) && accepts(input, element) &&
                    accepts(output, "[+]" + element),
                "invalid array write signature");
        for (size_t axis = 0; axis < rank; ++axis) typed(step.reads[axis], "int64");
        typed(step.reads.back(), element);
    } else {
        require(signature == string("\2\0\1\0\1", 5) && accepts(input, "[+]" + element) &&
                    library.parameter(base, -2) == "int64" && accepts(output, element),
                "invalid array read signature");
        for (size_t index = 1; index < step.reads.size(); ++index) typed(step.reads[index], "int64");
        typed(step.writes.front(), element);
    }
}

static std::optional<uint64_t> integerIndex(std::string_view group, std::string_view path) {
    if (!path.starts_with(group)) return {};
    path.remove_prefix(group.size() - group.ends_with('/'));
    if (!path.starts_with('/')) return {};
    uint8_t binary[32];
    uint64_t length, count;
    kvspace_segment_t member;
    if (kvspaceKeyEncode(path.data(), path.size(), nullptr, KVSPACE_TEXT_STRICT, binary, sizeof binary, &length) ||
        kvspaceKeyDecode(binary, length, nullptr, KVSPACE_KEY_BINARY, &member, 1, &count) ||
        count != 1 || member.directory || member.type != KVSPACE_INT64) return {};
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

static void bindField(const Library &library, Operand &input, const Operand &group, int column) {
    if (rwkernel_map_binding(loopInput(group.type))) {
        input.memberIndex = integerIndex(group.name, input.name);
        require(input.memberIndex.has_value(), "expected an integer member in " + input.name);
        typed(input, "int64", column);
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
        require(input.type == type, "structure field requires " + type);
    else typed(input, type, column);
    uint64_t length;
    require(!kvspaceKeyEncode(path.data(), path.size(), nullptr, KVSPACE_TEXT_STRICT, nullptr, 0, &length),
            "invalid field " + input.name);
    input.field.resize(length);
    require(!kvspaceKeyEncode(path.data(), path.size(), nullptr, KVSPACE_TEXT_STRICT,
                              reinterpret_cast<uint8_t *>(input.field.data()), length, &length),
            "cannot encode field " + input.name);
    input.name = group.name;
}

static bool integerResult(const Instruction &step) {
    if (step.writes.size() != 1) return false;
    if (step.function) return step.writes.front().type == "int64";
    return primitive(step.target) && !step.reads.empty() && step.reads.front().type == "int64" && !comparison(step.target);
}

static std::optional<std::pair<Operand, uint64_t>> constantMember(
    const Library &library, const Function &function, const Operand &value) {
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
    if (std::ranges::none_of(function.rows, [](const auto &entry) {
        return entry.second.target == "kvlang/_resolvekey";
    })) return lookups;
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
            step.successors.size() != 1 || !rwkernel_map_binding(loopInput(step.reads[0].type))) continue;
        auto &pointer = step.writes.front();
        auto next = step.successors.front();
        auto indirect = "*" + pointer.name;
        if (pointer.type != "*int64" || !pointer.name.starts_with('_') || singleUse[pointer.name] != row ||
            !singleUse[indirect] || predecessors[next] != 1) continue;
        auto destination = singleUse.at(indirect);
        auto &consumer = function.rows.at(destination);
        if (integerResult(consumer) && consumer.writes.front().name == indirect && consumer.successors.size() == 1) {
            while (next < destination) {
                const auto &operation = function.rows.at(next);
                if (operation.function || operation.successors.size() != 1 || operation.successors.front() != next + 1 ||
                    predecessors[next + 1] != 1 || operation.writes.size() != 1 || !operation.writes.front().name.starts_with('_') ||
                    (!primitive(operation.target) && operation.implementation != integerMemberLookup)) break;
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
        bool presence = (consumer.target == "_eq" || consumer.target == "_neq") &&
                        consumer.reads.size() == 2 && consumer.reads[1] == Operand{"", "*int64"};
        if (!presence && (consumer.target != "_copy" || consumer.reads.size() != 1)) continue;
        step.implementation = integerMemberLookup;
        pointer.type = presence ? "bool" : "int64";
        consumer.reads[0] = pointer;
        if (presence) consumer.reads[1] = {"", "bool"};
        else lookups.emplace(pointer.name, step.reads.front().name);
    }
    return lookups;
}

static Function foldMembers(const Library &library, Function function) {
    for (auto &[row, step] : function.rows)
        if ((step.target == "map/_new" || step.target == "struct/_new") && step.writes.size() == 1 &&
            rwkernel_group_binding(loopInput(step.writes[0].type)))
            function.localGroups.emplace(step.writes.front().name, step.writes.front());
    for (auto &[row, step] : function.rows) {
        if ((step.target != "_eq" && step.target != "_neq") || step.reads.size() != 2 ||
            step.reads[1] != Operand{"", "*int64"} || step.writes.size() != 1) continue;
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

static void stringAccess(const Library &library, Kernel &kernel, Instruction &step,
                         std::map<string, string> &types) {
    auto base = "/lib/" + step.target;
    bool character = step.target == "string/_char";
    bool pair = utf32Pair(step.target);
    bool slice = step.target == "string/_slice";
    bool copy = step.target == "_copy";
    size_t count = slice ? 3 : character || pair ? 2 : 1;
    string output = slice || copy ? "[]char/utf32" : character ? "char/utf32" : "int64";
    require(step.reads.size() == count && step.writes.size() == 1 &&
                library.implementationTarget(step.target) == (copy ? "compute" : "slot") &&
                library.text(base, "def rwkernel") == string{char(count), 0, 1, 0, 0} &&
                accepts(library.parameter(base, 1), output),
            "incompatible UTF-32 slot signature for " + step.target);
    auto check = [&](const Operand &value, const string &type) {
        require(value.type == type && (value.isMember() || value.name.empty() || types.emplace(value.name, type).first->second == type),
                "expected " + type + " for " + step.target);
    };
    for (size_t i = 0; i < count; ++i) {
        const auto &value = step.reads[i];
        string input = (character || slice) && i ? "int64" : "[]char/utf32";
        if (step.target == "string/_ord" && value.type == "char/utf32") input = value.type;
        require(accepts(library.parameter(base, -int(i + 1)), input), "incompatible read slot for " + step.target);
        if (input == "[]char/utf32" && utf32Literal(value)) continue;
        require(input == "int64" || types.contains(value.name), "string access requires a bound input, literal or character");
        check(value, input);
    }
    require(!step.writes.front().name.starts_with("*[0,-"), "cannot write a string result to a read parameter");
    check(step.writes[0], output);
    library.bindBuiltin(kernel, step.target);
    if (pair) {
        auto entry = std::ranges::find(kernel.implementations, step.target, &Implementation::name);
        step.implementation = "implementation" + to_string(entry - kernel.implementations.begin());
        if (entry == kernel.implementations.end()) {
            require(library.text("/lib/" + library.implementation(step.target) + "/compiler") == "clang", "expected clang for " + step.target);
            kernel.implementations.push_back({step.target, output, library.sources(step.target), {}, {}});
        }
    }
}

static void mapMember(const Library &library, Kernel &kernel, Instruction &step) {
    library.bindBuiltin(kernel, step.target);
    if (step.target != "kvlang/_resolvekey") {
        typed(step.writes.front(), step.target == "_copy" ? "int64" : "bool");
        return;
    }
    require(step.implementation == integerMemberAddress || step.implementation == integerMemberLookup,
            "map path escapes an immediate integer access. Retain the original key binding");
    string base = "/lib/" + step.target;
    require(library.implementationTarget(step.target) == "slot" &&
                library.text(base, "def rwkernel") == string("\2\0\1\0\0", 5) &&
                accepts(library.parameter(base, -1), step.reads[0].type) &&
                accepts(library.parameter(base, -2), "int64") &&
                accepts(library.parameter(base, 1), "int64"),
            "integer map access does not match registered slot signature");
    typed(step.reads[1], "int64", -2);
}

static void operation(const Library &library, Kernel &kernel, Instruction &step) {
    auto &name = step.target;
    auto count = step.reads.size();
    auto writes = step.writes.size();
    if (name == "_return" || name == "_goto" || name == "_branch") {
        size_t arity = name == "_return" ? 0 : name == "_goto" ? 1 : 3;
        require(!writes && count == arity, "invalid control flow " + name);
        if (name == "_branch") typed(step.reads[0], "bool");
        return;
    }
    require(writes == 1,
            "unsupported rwkernel " + name + ". Whole-function fusion requires a scalar result here");
    if (name == "_isnullptr") {
        require(count == 1, "isnullptr requires one parameter");
        typed(step.writes.front(), "bool");
        return;
    }
    if (arrayRead(name) || name == "compactarray/_set")
        return arrayAccess(library, kernel, step);
    auto base = "/lib/" + name;
    bool registered = library.find(base);
    if (registered) {
        auto signature = library.text(base, "def rwkernel");
        require(signature.size() == 5 && uint8_t(signature[0]) + (uint8_t(signature[1]) << 8) == int(count) &&
                    signature.substr(2) == string("\1\0\0", 3),
                base + ": expected fixed scalar signature");
        for (size_t i = 0; i < count; ++i) {
            string declared = library.parameter(base, -int(i + 1));
            auto &actual = step.reads[i].type;
            if (!accepts(declared, actual))
                throw Failure("expected " + declared + ", got " + actual, "type-mismatch", {}, -int(i + 1));
        }
    }
    if (numericConversion(name) && library.implementationTarget(name) == "slot") {
        require(count == 1 && (step.reads[0].type == "int64" || step.reads[0].type == "float64") &&
                    library.parameter(base, 1) == name.substr(1),
                "expected an explicit int64 or float64 conversion");
        library.bindBuiltin(kernel, name);
        typed(step.writes[0], name.substr(1));
        return;
    }
    bool equality = name == "_eq" || name == "_neq";
    if (!primitive(name) || (equality && count == 2 && step.reads[0].type != step.reads[1].type)) {
        typed(step.writes[0], implementation(library, kernel, step));
        return;
    }
    library.bindBuiltin(kernel, name);
    bool unary = name == "_copy" || name == "_not" || name == "_neg";
    require(count == (unary ? 1u : 2u), "wrong arity for " + name);
    bool numeric = name == "_mul" || name == "_add" || name == "_sub" || name == "_neg" || name == "_div" ||
                   (comparison(name) && !equality);
    string type = name == "_copy" || equality || numeric               ? step.reads[0].type
                  : name == "_and" || name == "_or" || name == "_not" ? "bool"
                                                                      : "int64";
    if (numeric) require(type == "int64" || type == "float64", "expected numeric operands");
    for (size_t i = 0; i < count; ++i)
        typed(step.reads[i], type, -int(i + 1));
    string output = comparison(name) ? "bool" : type;
    if (registered)
        require(accepts(library.parameter(base, 1), output),
                base + ": wrong primitive result");
    if (step.memberWrite) require(output == "int64", "integer map updates require an int64 result");
    else typed(step.writes[0], output);
}

static void validateFlow(const Kernel &kernel, Function &function) {
    using Names = std::set<string>;
    std::map<uint32_t, Names> incoming;
    bool region = kernel.region() && &function == &kernel.functions.front();
    Names inputs = function.inplace;
    for (auto &output : function.outputs)
        if (loopInput(output.type) == RWKERNEL_READ_ARRAY) inputs.insert(output.name);
    for (auto &operand : function.inputs) inputs.insert(operand.name);
    vector<std::pair<uint32_t, Names>> pending{{function.entry, inputs}};
    while (!pending.empty()) {
        auto [row, defined] = std::move(pending.back());
        pending.pop_back();
        auto [previous, first] = incoming.emplace(row, defined);
        if (!first) {
            if (!std::erase_if(previous->second, [&](auto &name) { return !defined.contains(name); })) continue;
            defined = previous->second;
        }
        auto &step = function.rows.at(row);
        if (region && step.target == "_return") continue;
        auto &uses = step.target == "_return" ? function.outputs : step.reads;
        for (size_t index = 0; index < uses.size(); ++index) {
            auto &name = uses[index].name;
            if (name.empty() || defined.contains(name) || name == "_" || step.target == "_isnullptr") continue;
            if (!index && step.implementation == integerMemberAddress && function.outputGroup(name)) continue;
            if (step.target == "_return" && (function.optional.contains(name) || function.recovery.contains(name))) continue;
            if (step.target == "_return" && name.starts_with("*[0,")) {
                function.unprovenWrites.try_emplace(name, row);
                continue;
            }
            auto key = instructionKey(function.name, row, step.target == "_return" ? 0 : -int(index + 1));
            if (name.contains('/') || name.starts_with('*'))
                throw Unsupported("path " + name + " needs runtime lookup", key);
            if (kernel.region() || step.target == "_return" || !scalar(uses[index].type))
                throw Failure("read before assignment " + name + ". Assign it on every path", "unassigned", key);
            function.unprovenReads.emplace(row, -int(index + 1));
            function.conditionalLocals.insert(name);
        }
        if (step.function) {
            auto child = std::ranges::find(kernel.functions, step.target, &Function::name);
            for (size_t i = 0; i < step.writes.size(); ++i) {
                const string &name = step.writes[i].name;
                if (name == "_" || !child->inplace.contains(child->outputs[i].name)) continue;
                if (name.starts_with("*[0,") && !function.inplace.contains(name))
                    throw Failure("inplace requires read and write access to " + name, "permission",
                                  instructionKey(function.name, row, int(i + 1)));
                if (!defined.contains(name)) function.conditionalLocals.insert(name);
            }
        }
        for (auto &write : step.writes) defined.insert(write.name);
        for (auto next : step.successors) pending.emplace_back(next, defined);
    }
}

static bool writesOnlyAtReturn(const Kernel &kernel, const Function &function) {
    if (!function.inplace.empty()) return false;
    for (auto &[row, step] : function.rows) {
        if (std::ranges::none_of(step.writes, [](auto &output) { return output.name.starts_with("*[0,"); })) continue;
        if (step.function) {
            auto callee = std::ranges::find(kernel.functions, step.target, &Function::name);
            if (step.writes.size() != 1 || !callee->writesAtReturn) return false;
        }
        std::set<uint32_t> seen;
        auto next = step.successors.front();
        while (function.rows.at(next).target != "_return") {
            auto &transfer = function.rows.at(next);
            if (!seen.insert(next).second) return false;
            if (transfer.target != "_goto" && (transfer.target != "_copy" ||
                transfer.reads.front().isMember() || function.conditionalLocals.contains(transfer.reads.front().name) ||
                function.optional.contains(transfer.reads.front().name) ||
                function.optional.contains(transfer.writes.front().name))) return false;
            next = transfer.successors.front();
        }
    }
    return true;
}

static void classifyRecursion(Function &function) {
    bool optionalOutput = std::ranges::any_of(function.outputs, [&](const Operand &output) {
        return function.optional.contains(output.name);
    });
    for (auto &[row, step] : function.rows) {
        if (!step.function || step.target != function.name) continue;
        std::map<string, size_t> origin;
        for (size_t i = 0; i < step.writes.size(); ++i) origin[step.writes[i].name] = i;
        auto next = row + 1;
        std::set<uint32_t> seen;
        while (seen.insert(next).second) {
            auto &transfer = function.rows.at(next);
            if (transfer.target == "_copy" && origin.contains(transfer.reads[0].name)) {
                origin[transfer.writes[0].name] = origin.at(transfer.reads[0].name);
            } else if (transfer.target != "_goto") break;
            next = transfer.successors.front();
        }
        auto &after = function.rows.at(next);
        if (after.target == "_return") {
            bool forwarded = true, direct = true;
            for (size_t i = 0; i < function.outputs.size(); ++i) {
                auto source = origin.find(function.outputs[i].name);
                forwarded &= source != origin.end() && source->second == i;
                direct &= step.writes[i].name == function.outputs[i].name;
            }
            if (forwarded) {
                if (direct || (!optionalOutput && function.writesAtReturn))
                    function.tail.insert(row);
                else if (optionalOutput)
                    function.retained.push_back({instructionKey(function.name, row),
                        "retain frame: a temporary and an optional output can have different bindings"});
                else
                    function.retained.push_back({instructionKey(function.name, row),
                        "retain frame: forwarding temporary outputs may expose writes before a failed call returns"});
                continue;
            }
        }
        string reason = after.function ? "still calls a function " + after.target
                                       : "still computes " + after.target.substr(1);
        if (after.target == "_return") reason = "changes the recursive output order or values";
        function.retained.push_back(
            {instructionKey(function.name, row), "non-tail recursion, retain frame: row " + to_string(next) + " " + reason});
    }
}

static const char *failureRisk(const Instruction &step) {
    if (std::ranges::any_of(step.reads, [](const auto &input) { return input.isMember(); }))
        return "element update cannot replay a nested structure field read";
    if (step.target == "string/_char" || step.target == "string/_ord" || step.target == "string/_slice" ||
        step.target == "compactarray/_at")
        return "element update cannot replay a nested indexed access";
    if ((step.target == "_div" || step.target == "_mod") && step.reads.front().type == "int64" &&
        (!step.reads[1].name.empty() || !step.reads[1].bits))
        return "nested call requires a nonzero constant divisor";
    if (step.target == "_int64" && step.reads.front().type != "int64")
        return "element update cannot replay a nested checked conversion";
    if (step.target == "kvlang/_resolvekey" || step.implementation == integerMemberLookup)
        return "element update cannot replay a nested member access";
    if (!step.implementation.empty() && step.writes.front().type == "bool")
        return "element update cannot replay a nested C boolean check";
    return nullptr;
}

static bool mayFail(const Function &function) {
    return !function.optional.empty() || !function.conditionalLocals.empty() ||
           std::ranges::any_of(function.rows, [](const auto &row) { return failureRisk(row.second); });
}

static bool branchesRecursively(const Function &function, uint32_t row) {
    std::set<uint32_t> visited;
    unsigned calls = 0;
    while (visited.insert(row).second) {
        const auto &step = function.rows.at(row);
        if (step.function && step.target == function.name && ++calls == 2) return true;
        if (step.successors.size() != 1) break;
        row = step.successors.front();
    }
    return false;
}

static LeafReturn planLeaf(const Function &function, const Diagnostics &diagnostics) {
    if (!function.frameWords || !function.optional.empty() || !function.unprovenWrites.empty()) return {};
    unsigned budget = diagnostics.recursiveBudget.value_or(8) / function.continuations.size();
    if (!budget) return {};
    auto straight = [&](uint32_t row, vector<uint32_t> &path) {
        std::set<uint32_t> seen;
        while (seen.insert(row).second && path.size() < budget) {
            auto &step = function.rows.at(row);
            if (std::ranges::any_of(step.reads, [](const auto &input) { return input.isMember(); })) break;
            if (step.target == "_return" || step.target == "_branch") return row;
            if (!primitive(step.target) || step.target == "_div" || step.target == "_mod" ||
                step.target == "_isnullptr" || !step.implementation.empty()) break;
            if (step.target != "_goto") path.push_back(row);
            row = step.successors.front();
        }
        return 0u;
    };
    LeafReturn leaf;
    leaf.branch = straight(function.entry, leaf.guard);
    if (!leaf.branch) return {};
    auto &branch = function.rows.at(leaf.branch);
    if (branch.target != "_branch") return {};
    for (size_t side = 0; side < 2; ++side) {
        leaf.result.clear();
        auto end = straight(branch.successors[side], leaf.result);
        if (end && function.rows.at(end).target == "_return" && leaf.guard.size() + leaf.result.size() + 2 <= budget) {
            if (!diagnostics.recursiveBudget && !branchesRecursively(function, branch.successors[1 - side])) return {};
            leaf.first = side == 0;
            return leaf;
        }
    }
    return {};
}

static uint16_t decreasingInput(const Function &function) {
    std::map<string, const Instruction *> definitions;
    for (const auto &[row, step] : function.rows)
        for (const auto &output : step.writes)
            if (!definitions.emplace(output.name, &step).second) definitions[output.name] = nullptr;
    for (size_t index = 0; index < function.inputs.size(); ++index) {
        const auto &input = function.inputs[index];
        if (input.type != "int64" || function.optional.contains(input.name)) continue;
        if (std::ranges::all_of(function.continuations, [&](const auto &call) {
                const auto &argument = function.rows.at(call.first).reads[index];
                auto definition = definitions.find(argument.name);
                if (definition == definitions.end() || !definition->second) return false;
                const auto &step = *definition->second;
                return step.target == "_sub" && step.reads[0].name == input.name &&
                       step.reads[1].name.empty() && int64_t(step.reads[1].bits) > 0;
            })) return index + 1;
    }
    return 0;
}

static void planContinuations(const Kernel &kernel, Function &function) {
    std::map<uint32_t, std::set<string>> live;
    bool changed;
    do {
        changed = false;
        for (auto &[row, step] : std::views::reverse(function.rows)) {
            std::set<string> required;
            for (auto next : step.successors) {
                const auto &successor = live[next];
                required.insert(successor.begin(), successor.end());
            }
            for (auto &output : step.writes) required.erase(output.name);
            if (step.function) {
                auto child = std::ranges::find(kernel.functions, step.target, &Function::name);
                for (size_t i = 0; i < step.writes.size(); ++i)
                    if (child->inplace.contains(child->outputs[i].name)) required.insert(step.writes[i].name);
            }
            for (const auto &input : step.target == "_return" ? function.outputs : step.reads) {
                if (input.name.empty() || input.name == "_") continue;
                if (step.target == "_isnullptr") {
                    if (function.optional.contains("*" + input.name)) required.insert(input.name);
                } else {
                    required.insert(input.name);
                    if (function.optional.contains(input.name)) required.insert(input.name.substr(1));
                }
            }
            if (live[row] != required) {
                changed = true;
                live[row] = std::move(required);
            }
        }
    } while (changed);
    for (auto &[row, step] : function.rows) {
        if (!step.function || step.target != function.name) continue;
        auto saved = live.at(step.successors.front());
        saved.erase(step.writes.front().name);
        saved.erase(function.outputs.front().name);
        for (const auto &input : function.inputs)
            if (readView(input.type)) saved.erase(input.name);
        std::erase_if(saved, [&](const auto &name) { return function.frameLocals.contains(name); });
        size_t words = 1 + saved.size() + function.localWords;
        if (words > UINT16_MAX) throw Unsupported("too many live values at recursive call");
        function.frameWords = std::max(function.frameWords, uint16_t(words));
        function.continuations[row] = {saved.begin(), saved.end()};
    }
}

static void lower(const Library &library, Kernel &kernel, Function &function, std::set<string> &active) {
    active.insert(function.name);
    kernel.sources.emplace_back(function.name, function.ctime);
    bool region = kernel.region() && &function == &kernel.functions.front();
    std::map<string, string> types;
    for (auto &input : function.inputs) {
        if (!readView(input.type)) typed(input, input.type);
        types[input.name] = input.type;
    }
    for (auto &output : function.outputs) {
        if (output.type == "[]char/utf32") {
            require(!region && !function.inplace.contains(output.name), "text results require a separate output key");
            continue;
        }
        if (loopInput(output.type) == RWKERNEL_READ_ARRAY) {
            require(&function == &kernel.functions.front(), "nested array output requires a separate call");
            require(std::ranges::none_of(function.rows, [&](const auto &row) {
                return row.second.function && row.second.target == function.name;
            }), "cannot suspend a writable array across recursive calls");
            if (region || function.inplace.contains(output.name)) types[output.name] = output.type;
            continue;
        }
        if ((region && rwkernel_group_binding(loopInput(output.type))) ||
            (function.recovery.contains(output.name) && output.type == "char/utf32"))
            types[output.name] = output.type;
        else {
            typed(output, output.type);
            if (function.inplace.contains(output.name)) types[output.name] = output.type;
        }
    }
    for (auto &[row, step] : function.rows) {
        try {
            bool text = step.utf32Access();
            bool member = step.target == "kvlang/_resolvekey" || step.implementation == integerMemberLookup;
            if (step.memberWrite) {
                auto &output = step.writes.front();
                const auto &group = function.bindingSlot(output);
                require(region && function.outputGroup(group.name),
                        "map updates require a bound output group and a recovery point");
                if (&group != &output) bindField(library, output, group, 1);
            }
            if (!step.function && !member && !text && !primitive(step.target) && !numericConversion(step.target) &&
                !arrayRead(step.target) && step.target != "compactarray/_set")
                requireCompute(library, step.target);
            for (size_t index = 0; index < step.reads.size(); ++index) {
                auto &input = step.reads[index];
                if (step.target == "_isnullptr") {
                    auto slot = region && types.contains(input.name) ? input.name : "*" + input.name;
                    require(std::ranges::find(function.inputs, slot, &Operand::name) != function.inputs.end() ||
                                std::ranges::find(function.outputs, slot, &Operand::name) != function.outputs.end(),
                            "isnullptr requires a parameter slot");
                    continue;
                }
                if (step.function && (input.name == "_" || utf32Literal(input))) continue;
                const auto &slot = function.bindingSlot(input);
                if (&slot != &input) {
                    if (!input.isMember()) bindField(library, input, slot, -int(index + 1));
                    continue;
                }
                if (text) continue;
                if ((step.function && readView(input.type)) ||
                    (member && index == 0 && rwkernel_map_binding(loopInput(input.type)))) {
                    require(types.contains(input.name) && types.at(input.name) == input.type,
                            "view needs a matching bound input");
                    continue;
                }
                if (arrayRead(step.target) && index == 0) {
                    require(types.contains(input.name) && types.at(input.name) == input.type,
                            "array type mismatch");
                    continue;
                }
                if (types.contains(input.name)) typed(input, types.at(input.name), -int(index + 1));
                else typed(input, input.type, -int(index + 1));
                require(region || !input.name.starts_with("*[0,") || input.name.starts_with("*[0,-") ||
                            function.inplace.contains(input.name),
                        "cannot read output parameter");
            }
            if (text) {
                stringAccess(library, kernel, step, types);
                continue;
            }
            if (member) {
                mapMember(library, kernel, step);
            } else if (!step.function) {
                if (region && step.target == "compactarray/_set" && step.writes.size() == 1) {
                    auto &array = step.writes.front();
                    const auto &root = function.bindingSlot(array);
                    if (&root != &array) bindField(library, array, root, 1);
                }
                operation(library, kernel, step);
            } else {
                require(step.target == function.name || !active.contains(step.target),
                        "mutual recursion through " + step.target);
                auto child = std::ranges::find(kernel.functions, step.target, &Function::name);
                if (child == kernel.functions.end()) {
                    auto &callee = kernel.functions.emplace_back(foldMembers(library, library.function(step.target)));
                    lower(library, kernel, callee, active);
                    child = std::ranges::find(kernel.functions, step.target, &Function::name);
                }
                require(step.reads.size() == child->inputs.size() &&
                            step.writes.size() == child->outputs.size(),
                        "wrong argument count for " + step.target);
                auto bind = [&](Operand &argument, const Operand &parameter, int column) {
                    if (step.target == function.name && column < 0 && readView(parameter.type))
                        require(argument.name == parameter.name && !argument.isMember(),
                                "recursive calls must preserve the original read-only key in " + parameter.name);
                    if (argument.name == "_" && !child->optional.contains(parameter.name))
                        throw Failure("only optional parameters allow _", "missing-binding", {}, column);
                    if (column > 0 && parameter.type == "[]char/utf32" && (argument.name == "_" || argument.type == parameter.type)) return;
                    if (column < 0 && readView(parameter.type)) {
                        if (argument.name == "_" || kvlangXvalueLangtypeMatches(
                                {parameter.type.data(), parameter.type.size()}, {argument.type.data(), argument.type.size()}))
                            return;
                        if (argument.type.starts_with("[+]") && parameter.type.starts_with("[]"))
                            throw Unsupported("cannot establish a single array axis for " + step.target);
                    }
                    typed(argument, parameter.type, column);
                };
                for (size_t i = 0; i < step.reads.size(); ++i)
                    bind(step.reads[i], child->inputs[i], -int(i + 1));
                if (step.memberWrite) {
                    require(child->outputs.front().type == "int64" && child->writesAtReturn &&
                                child->unprovenWrites.empty() && child->optional.empty() && !child->frameWords &&
                                std::ranges::all_of(child->inputs, [](const Operand &input) { return scalar(input.type); }),
                            "member destination requires a single scalar result written at return");
                } else {
                    for (size_t i = 0; i < step.writes.size(); ++i)
                        bind(step.writes[i], child->outputs[i], int(i + 1));
                }
            }
            if (step.target == "compactarray/_shape") {
                const auto &source = function.bindingSlot(step.reads.front()).name;
                require(function.inplace.contains(source) || std::ranges::any_of(function.inputs, [&](const auto &input) {
                    return input.name == source;
                }), "shape requires an array bound to the original key");
                const auto &shape = step.writes.front();
                require(types.emplace(shape.name, shape.type).first->second == shape.type, "shape type mismatch");
                continue;
            }
            if (step.target == "compactarray/_set" || step.memberWrite) continue;
            for (auto &write : step.writes) {
                require(!write.name.empty() && !write.name.starts_with("*[0,-"),
                        "invalid write " + write.name);
                if (step.function && write.type == "[]char/utf32") {
                    require(types.emplace(write.name, write.type).first->second == write.type, "text result type mismatch");
                    continue;
                }
                if (write.name.starts_with("*")) {
                    auto output = std::ranges::find(function.outputs, write.name, &Operand::name);
                    require(output != function.outputs.end(), "nonlocal write " + write.name);
                    typed(write, output->type);
                }
                if (write.name != "_") typed(write, types.emplace(write.name, write.type).first->second);
            }
        } catch (Failure &failure) {
            if (failure.location.empty()) {
                failure.location = instructionKey(function.name, row, failure.column);
                if (failure.column || step.function)
                    failure.notes.push_back(
                        {instructionKey(function.name, row), "while checking " + step.target});
            } else {
                failure.notes.push_back(
                    {instructionKey(function.name, row), "called " + step.target + " here"});
            }
            throw;
        }
    }
    require(!function.outputs.empty(), function.name + " has no output slots for a whole-function kernel");
    validateFlow(kernel, function);
    function.writesAtReturn = writesOnlyAtReturn(kernel, function);
    classifyRecursion(function);
    if (!function.retained.empty())
        require(std::ranges::none_of(function.rows, [](const auto &row) {
            return std::ranges::any_of(row.second.writes, [](const auto &write) { return write.type == "[]char/utf32"; });
        }), "a borrowed string slice cannot cross a suspended recursive call");
    bool localShape = std::ranges::any_of(function.rows, [](const auto &row) {
        return row.second.target == "compactarray/_shape";
    });
    bool traceRecursion = !kernel.region() && (!function.tail.empty() || !function.retained.empty()) &&
                          (!kernel.functions.front().inplace.empty() || std::ranges::any_of(kernel.functions, mayFail));
    function.traceTail = !function.tail.empty() && traceRecursion;
    if (region || (!kernel.region() && (function.retained.empty() || traceRecursion || localShape))) {
        for (const auto &[row, step] : function.rows) {
            for (size_t column = 0; column < step.writes.size(); ++column) {
                const auto &output = step.writes[column];
                const auto &name = output.name;
                if (name == "_" || name.starts_with("*")) continue;
                if (region && std::ranges::find(function.outputs, name, &Operand::name) != function.outputs.end()) continue;
                uint8_t kind = step.target == "kvlang/_resolvekey" ? RWKERNEL_INTEGER_MAP :
                               step.target == "compactarray/_shape" ? RWKERNEL_READ_ARRAY :
                               output.type == "[]char/utf32" ? RWKERNEL_UTF32_VIEW : scalar(output.type);
                if (function.frameLocals.try_emplace(name, uint64_t(row) << 32 | (column + 1) << 8 | kind).second)
                    function.localWords += kind == RWKERNEL_READ_ARRAY ? 2 + KVLANG_XVALUE_COMPACT_MAX_AXES :
                                           kind == RWKERNEL_UTF32_VIEW ? 4 : 2;
            }
        }
    }
    if (!function.retained.empty() && !kernel.region() && &function == &kernel.functions.front() &&
        function.outputs.size() == 1 && function.tail.empty() && function.conditionalLocals.empty() &&
        function.writesAtReturn) {
        planContinuations(kernel, function);
        function.depthInput = decreasingInput(function);
    } else if (!function.retained.empty()) {
        Unsupported error("non-tail recursion requires a KVSpace frame for each call", "/lib/" + function.name);
        error.notes = function.retained;
        throw error;
    }
    active.erase(function.name);
}

void lowerRegion(const Library &library, Kernel &region) {
    std::set<string> active;
    lower(library, region, region.functions.front(), active);
    if (!region.functions.front().writesElements) return;
    for (auto &function : region.functions) {
        require(function.conditionalLocals.empty() && (function.writesElements || function.optional.empty()) &&
                    function.tail.empty(),
                "element update cannot replay a call with conditional bindings or recursion");
        if (function.writesElements) continue;
        for (auto &[row, step] : function.rows)
            if (const auto *reason = failureRisk(step)) throw Unsupported(reason);
    }
}

vector<Kernel> compile(const Library &library, const string &path, Diagnostics &diagnostics, uint32_t requestedHeader) {
    require(path.starts_with("/lib/"), "expected /lib/foo");
    string name = path.substr(5);
    auto start = name.rfind('/') + 1;
    string leaf = name.substr(start);
    bool direct = leaf.starts_with('_');
    if (direct) leaf.erase(0, 1);
    require(
        !leaf.empty() && !name.starts_with('/') && name.find("//") == string::npos &&
            name.find('.') == string::npos && (std::isalpha(uint8_t(leaf[0])) || uint8_t(leaf[0]) >= 128) &&
            std::ranges::all_of(leaf, [](unsigned char c) { return c >= 128 || std::isalnum(c) || c == '_'; }),
        "expected a rwfunc or rwkernel name");
    if (direct) {
        require(!requestedHeader, "loop entry requires a rwfunc");
        Kernel kernel;
        kernel.name = name;
        kernel.implementations.push_back(readImplementation(library, kernel, name));
        vector<Kernel> result;
        result.push_back(std::move(kernel));
        return result;
    }
    string symbol = name.substr(0, start) + "_" + leaf;
    string owner = "/lib/" + symbol;
    require(!primitive(symbol) && (!library.find(owner) || library.text(owner, "def rwkernel").substr(5) == name),
            "/lib/" + name + " cannot publish " + owner + ": " + symbol + " already belongs to a rwkernel");
    auto root = library.function(name);
    if (requestedHeader) {
        vector<Finding> missed;
        auto regions = extractRegions(library, foldMembers(library, root), missed, requestedHeader);
        if (regions.empty()) {
            Unsupported failure("no compilable loop at this entry", instructionKey(name, requestedHeader));
            failure.notes = std::move(missed);
            throw failure;
        }
        library.verifyPositions(root);
        return regions;
    }
    for (auto &[row, step] : root.rows) {
        if (!step.function && (step.target == "_div" || step.target == "_mod") && step.reads.size() == 2) {
            auto &divisor = step.reads[1];
            if (divisor.name.empty() && divisor.type == "int64" && !divisor.bits)
                diagnostics.report("warning", "-Wdivision-by-zero", instructionKey(name, row, -2),
                                   step.target + " has a constant zero divisor. This path returns -EDOM");
        }
    }
    Kernel kernel;
    kernel.name = symbol;
    kernel.functions.push_back(foldMembers(library, root));
    std::set<string> active;
    try {
        lower(library, kernel, kernel.functions.front(), active);
    } catch (Unsupported &failure) {
        vector<Finding> missed;
        auto &checked = kernel.functions.front();
        auto regions = extractRegions(library, checked.retained.empty() ? foldMembers(library, root) : checked, missed, 0);
        if (regions.empty()) {
            failure.notes.insert(failure.notes.end(), missed.begin(), missed.end());
            throw;
        }
        library.verifyPositions(root);
        diagnostics.explain(failure, path, true);
        if (diagnostics.missed)
            for (auto &item : missed)
                diagnostics.report("remark", "-Rpass-missed=fusion", item.location, item.message);
        return regions;
    }
    auto &function = kernel.functions.front();
    if (!function.tail.empty() || function.frameWords) library.verifyPositions(root);
    function.leaf = planLeaf(function, diagnostics);
    if (function.leaf.branch && diagnostics.passed)
        diagnostics.report("remark", "-Rpass=fusion", instructionKey(function.name, function.leaf.branch),
                           "inline terminal branch at " + to_string(function.continuations.size()) + " recursive call sites");
    if (function.frameWords && !function.leaf.branch && diagnostics.missed)
        diagnostics.report("remark", "-Rpass-missed=fusion", instructionKey(function.name, function.entry),
                           "retain recursive calls: no safe terminal branch within the inline budget and branching policy");
    vector<Kernel> result;
    result.push_back(std::move(kernel));
    return result;
}
}
