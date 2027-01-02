#include "analysis.hpp"
#include <charconv>
#include <kvlangxvalue/kvlangxvalue.h>
#include <kvlangxvalue/langtype.h>
#include <rwkernel_argument.h>

namespace v9 {
uint8_t scalar(const string &type) {
    if (type == "int64") return RWKERNEL_INT64;
    if (type == "bool") return RWKERNEL_BOOL;
    if (type == "float32") return RWKERNEL_FLOAT32;
    if (type == "float64") return RWKERNEL_FLOAT64;
    return 0;
}

bool localScalar(const Operand &value) {
    return scalar(value.type) || (value.type == "uint8" && !value.name.empty() && !value.name.starts_with('*'));
}

static bool numericScalar(const string &type) {
    return type == "int64" || type == "float32" || type == "float64";
}

uint32_t arrayElementBytes(const string &type) {
    if (!type.starts_with('[')) return 0;
    auto end = type.find(']');
    if (end == string::npos || end + 1 == type.size()) return 0;
    auto base = kvlangXvalueStringViewMake(type.data() + end + 1, type.size() - end - 1);
    kvlangXvalueLangtype element;
    kvlangXvalueLangtypeParse(base, &element);
    return element.form == KVLANG_XVALUE_FORM_SCALAR ? element.scalar_width : 0;
}

uint8_t loopInput(const string &type) {
    if (type.starts_with('[') && type.ends_with("]bit")) return RWKERNEL_BODY_LENGTH;
    if (type == "[]char/utf32") return RWKERNEL_UTF32_VIEW;
    if (type.starts_with("/lib/") && type.ends_with('/')) return RWKERNEL_STRUCTURE_VIEW;
    if (type == "'int64'int64") return RWKERNEL_INTEGER_MAP;
    if (type == "'[int64]'int64") return RWKERNEL_POSITION_MAP;
    if (arrayElementBytes(type)) return RWKERNEL_READ_ARRAY;
    return scalar(type);
}

bool readView(const string &type) {
    return rwkernel_read_view(loopInput(type));
}

bool isComparison(const string &name) {
    return name == "_eq" || name == "_neq" || name == "_lt" || name == "_le" || name == "_gt" || name == "_ge";
}

bool primitive(const string &name) {
    static const std::set<string> operations{"_copy", "_neg",    "_not",  "_add",    "_sub",      "_mul",    "_div",
                                             "_mod",  "_and",    "_or",   "_bitand", "_bitor",    "_bitxor", "_shl",
                                             "_shr",  "_branch", "_goto", "_return", "_isnullptr"};
    return operations.contains(name) || isComparison(name);
}

static bool accepts(const string &allowed, const string &type) {
    return allowed == "[]bit" || ("|" + allowed + "|").find("|" + type + "|") != string::npos;
}

void bindScalarType(Operand &operand, const string &expected, int column) {
    if (!operand.type.empty() && operand.type != expected)
        throw Failure("expected " + expected + ", got " + operand.type, "type-mismatch", {}, column);
    operand.type = expected;
    if (!localScalar(operand)) {
        Unsupported failure(expected.empty() ? "cannot resolve type of " + operand.name : "unsupported scalar " + expected);
        failure.column = column;
        throw failure;
    }
}

uint8_t argumentMask(const string &type) {
    if (type == "[]bit") return RWKERNEL_XVALUE;
    uint8_t mask = 0;
    size_t start = 0;
    for (;;) {
        auto end = type.find('|', start);
        auto member = type.substr(start, end - start);
        auto tag = member == "[]char/utf32"   ? int(RWKERNEL_UTF32)
                   : member == "[]char/utf8"  ? int(RWKERNEL_UTF8)
                   : member == "[]char/ascii" ? int(RWKERNEL_ASCII)
                                              : scalar(member);
        requireFusion(tag && !(mask & tag), "invalid scalar declaration " + type);
        mask |= tag;
        if (end == string::npos) return mask;
        start = end + 1;
    }
}

void requireCompute(const Library &library, const string &name) {
    auto target = library.implementationTarget(name);
    if (target.empty() && library.find("/lib/" + name))
        throw Unsupported("no C implementation of " + name + " for " RWKERNEL_CPU_ARCHITECTURE, "/lib/" + name,
                          "unsupported-architecture");
    if (target.empty())
        throw Unsupported("unsupported rwkernel " + name + ". No C implementation registered in /lib/" + name, {},
                          "missing-rwkernel");
    if (target != "compute")
        throw Unsupported("unsupported rwkernel " + name + " (" + target + " execution requires the runtime)", {},
                          "runtime-dispatch");
}

Implementation readImplementation(const Library &library, Kernel &kernel, const string &name) {
    if (!kernel.standalone()) library.requireNative(name);
    requireCompute(library, name);
    string base = "/lib/" + name;
    string dependency = library.implementation(name);
    string prefix = "/lib/" + dependency;
    auto time = library.ctime(dependency);
    string compiler = library.text(prefix + "/compiler");
    requireFusion(compiler == "clang", "cannot fuse C with " + compiler);
    auto signature = library.text(base, "def rwkernel");
    requireFusion(signature.size() == 5 && signature.substr(2) == string("\1\0\0", 3),
                  base + ": expected fixed inputs and one scalar output");
    unsigned count = uint8_t(signature[0]) | (uint8_t(signature[1]) << 8);
    Implementation entry{name, library.parameter(base, 1), library.sources(name), {}, {}};
    entry.unionResult = argumentMask(entry.result) == RWKERNEL_XVALUE || entry.result.contains('|');
    for (unsigned i = 1; i <= count; ++i) {
        auto type = library.parameter(base, -int(i));
        entry.unions.push_back(argumentMask(type) == RWKERNEL_XVALUE || type.contains('|'));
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
        requireFusion(scalar(output) && accepts(entry.result, output), "expected one scalar result from " + entry.result);
        entry.result = output;
    }
    requireFusion(scalar(entry.result), "unsupported scalar " + entry.result);
    entry.inputs = std::move(types);
    step.implementation = "implementation" + to_string(kernel.implementations.size());
    kernel.implementations.push_back(std::move(entry));
    return kernel.implementations.back().result;
}

static void arrayAccess(const Library &library, Kernel &kernel, Instruction &step) {
    string base = "/lib/" + step.target;
    bool write = step.target == "ndarray/_set";
    auto &array = write ? step.writes.front() : step.reads.front();
    const auto &type = array.type;
    requireFusion(loopInput(type) == RWKERNEL_READ_ARRAY && !array.name.empty(), "expected an ndarray");
    auto end = type.data() + type.find(']');
    string element(end + 1);
    requireFusion(library.implementationTarget(step.target) == "slot", "expected array slot kernel");
    auto signature = library.text(base, "def rwkernel");
    auto input = library.parameter(base, -1);
    auto output = library.parameter(base, 1);
    library.bindBuiltin(kernel, step.target);
    if (step.target == "ndarray/_shape") {
        auto &dimensions = step.writes.front();
        requireFusion(step.reads.size() == 1 && signature == string("\1\0\1\0\0", 5) && accepts(input, "[+]" + element) &&
                          output == "[]int64",
                      "invalid array shape signature");
        requireFusion(!dimensions.name.empty() && !dimensions.name.starts_with('*') && dimensions.type == output,
                      "shape requires a local []int64 result");
        return;
    }
    if (step.target == "ndarray/_numel") {
        requireFusion(step.reads.size() == 1 && signature == string("\1\0\1\0\0", 5) && accepts(input, "[+]" + element) &&
                          output == "int64",
                      "invalid array count signature");
        bindScalarType(step.writes.front(), output);
        return;
    }
    auto cursor = type.data() + 1;
    bool variableRank = type.starts_with("[+]");
    if (variableRank) cursor = end;
    uint64_t bytes = arrayElementBytes(type);
    while (cursor != end) {
        uint32_t width;
        auto [next, error] = std::from_chars(cursor, end, width);
        requireFusion(error == std::errc() && bytes * width <= UINT32_MAX, "invalid dimension " + type);
        bytes *= width;
        step.dimensions.push_back(width);
        if (next == end) break;
        requireFusion(*next == ',' && next + 1 < end, "invalid shape " + type);
        cursor = next + 1;
    }
    auto rank = variableRank ? step.reads.size() - 1 : step.dimensions.empty() ? 1 : step.dimensions.size();
    requireFusion(rank && rank <= KVLANG_XVALUE_COMPACT_MAX_AXES && step.reads.size() == 1 + rank, "wrong array rank");
    if (write) {
        auto &outputs = kernel.functions.front().outputs;
        auto destination = std::ranges::find(outputs, array.name, &Operand::name);
        requireFusion(destination != outputs.end() && (array.isMember() || destination->type == array.type),
                      "unbound array destination");
        requireFusion(signature == string("\1\0\1\0\1", 5) && accepts(input, element) && accepts(output, "[+]" + element),
                      "invalid array write signature");
        for (size_t axis = 0; axis < rank; ++axis) bindScalarType(step.reads[axis], "int64");
        bindScalarType(step.reads.back(), element);
    } else {
        requireFusion(signature == string("\2\0\1\0\1", 5) && accepts(input, "[+]" + element) &&
                          library.parameter(base, -2) == "int64" && accepts(output, element),
                      "invalid array read signature");
        for (size_t index = 1; index < step.reads.size(); ++index) bindScalarType(step.reads[index], "int64");
        bindScalarType(step.writes.front(), element);
    }
}

void analyzeTextAccess(const Library &library, Kernel &kernel, Instruction &step, std::map<string, string> &types) {
    auto base = "/lib/" + step.target;
    bool character = step.target == "string/_char";
    bool pair = utf32Pair(step.target);
    bool slice = step.target == "string/_slice";
    bool copy = step.target == "_copy";
    size_t count = slice ? 3 : character || pair ? 2 : 1;
    string output = slice || copy ? "[]char/utf32" : character ? "char/utf32" : "int64";
    requireFusion(step.reads.size() == count && step.writes.size() == 1 &&
                      library.implementationTarget(step.target) == (copy ? "compute" : "slot") &&
                      library.text(base, "def rwkernel") == string{char(count), 0, 1, 0, 0} &&
                      accepts(library.parameter(base, 1), output),
                  "incompatible UTF-32 slot signature for " + step.target);
    auto check = [&](const Operand &value, const string &type) {
        requireFusion(value.type == type &&
                          (value.isMember() || value.name.empty() || types.emplace(value.name, type).first->second == type),
                      "expected " + type + " for " + step.target);
    };
    for (size_t i = 0; i < count; ++i) {
        const auto &value = step.reads[i];
        string input = (character || slice) && i ? "int64" : "[]char/utf32";
        if (step.target == "string/_ord" && value.type == "char/utf32") input = value.type;
        requireFusion(accepts(library.parameter(base, -int(i + 1)), input), "incompatible read slot for " + step.target);
        if (input == "[]char/utf32" && utf32Literal(value)) continue;
        requireFusion(input == "int64" || types.contains(value.name),
                      "string access requires a bound input, literal or character");
        check(value, input);
    }
    requireFusion(!step.writes.front().name.starts_with("*[0,-"), "cannot write a string result to a read parameter");
    check(step.writes[0], output);
    library.bindBuiltin(kernel, step.target);
    if (pair) {
        auto entry = std::ranges::find(kernel.implementations, step.target, &Implementation::name);
        step.implementation = "implementation" + to_string(entry - kernel.implementations.begin());
        if (entry == kernel.implementations.end()) {
            requireFusion(library.text("/lib/" + library.implementation(step.target) + "/compiler") == "clang",
                          "expected clang for " + step.target);
            kernel.implementations.push_back({step.target, output, library.sources(step.target), {}, {}});
        }
    }
}

void analyzeMapMember(const Library &library, Kernel &kernel, Instruction &step) {
    library.bindBuiltin(kernel, step.target);
    if (step.target != "kvlang/_resolvekey") {
        bindScalarType(step.writes.front(), step.target == "_copy" ? "int64" : "bool");
        return;
    }
    requireFusion(step.implementation == integerMemberAddress || step.implementation == integerMemberLookup,
                  "map path escapes an immediate integer access. Retain the original key binding");
    string base = "/lib/" + step.target;
    requireFusion(library.implementationTarget(step.target) == "slot" &&
                      library.text(base, "def rwkernel") == string("\2\0\1\0\0", 5) &&
                      accepts(library.parameter(base, -1), step.reads[0].type) &&
                      accepts(library.parameter(base, -2), "int64") && accepts(library.parameter(base, 1), "int64"),
                  "integer map access does not match registered slot signature");
    bindScalarType(step.reads[1], "int64", -2);
}

void Library::checkReadType(Kernel &kernel, Operand &operand, const string &declared) const {
    const auto &value = operand.type;
    if (declared == "[]bit" || declared == value) return;
    uint64_t required;
    auto record = [](void *context, const uint8_t *name, size_t length, const uint8_t *parent, size_t size) {
        auto &parents = static_cast<Kernel *>(context)->typeParents;
        string key(reinterpret_cast<const char *>(name), length);
        std::string_view type(reinterpret_cast<const char *>(parent), size);
        return parents.try_emplace(std::move(key), type).first->second == type;
    };
    int check = kvlangLayoutReadConstraint(layout, declared.c_str(), value.c_str(), &required, &kernel, record);
    requireFusion(check >= 0, "cannot prove " + declared + " from " + value + " without a concrete shape");
    if (check != KVLANG_READ_PROVEN) operand.requiredSize = required;
    if (check == KVLANG_READ_PACKED_BITS) operand.measurement = Measurement::BitsToBytes;
}

void Library::bindMeasurement(Kernel &kernel, Operand &operand, const string &declared, Measurement unit) const {
    if (operand.name == "_") return;
    auto type = loopInput(operand.type);
    requireFusion(!rwkernel_group_binding(type), "a group has no single payload");
    requireFusion(type || utf32Literal(operand) || (!operand.isMember() && operand.name.starts_with("*[0,-")),
                  "no payload view for " + operand.type);
    if (type != RWKERNEL_BODY_LENGTH) operand.measurement = unit;
    checkReadType(kernel, operand, declared);
}

void analyzeOperation(const Library &library, Kernel &kernel, Instruction &step) {
    auto &name = step.target;
    auto count = step.reads.size();
    auto writes = step.writes.size();
    if (name == "_return" || name == "_goto" || name == "_branch") {
        size_t arity = name == "_return" ? 0 : name == "_goto" ? 1 : 3;
        requireFusion(!writes && count == arity, "invalid control flow " + name);
        if (name == "_branch") bindScalarType(step.reads[0], "bool");
        return;
    }
    requireFusion(writes == 1, "unsupported rwkernel " + name + ". Whole-function fusion requires a scalar result here");
    if (name == "_isnullptr") {
        requireFusion(count == 1, "isnullptr requires one parameter");
        bindScalarType(step.writes.front(), "bool");
        return;
    }
    if (name == "xvalue/_bodylen") {
        string base = "/lib/" + name;
        requireFusion(count == 1 && library.implementationTarget(name) == "slot" &&
                          library.text(base, "def rwkernel") == string("\1\0\1\0\0", 5) &&
                          library.parameter(base, -1) == "[]bit" && library.parameter(base, 1) == "int64",
                      "expected xvalue/_bodylen([]bit) -> (int64)");
        library.bindBuiltin(kernel, name);
        library.bindMeasurement(kernel, step.reads.front(), "[]bit", Measurement::Bytes);
        bindScalarType(step.writes.front(), "int64", 1);
        return;
    }
    if (arrayRead(name) || name == "ndarray/_set") return arrayAccess(library, kernel, step);
    auto base = "/lib/" + name;
    bool registered = library.find(base);
    if (registered) {
        auto signature = library.text(base, "def rwkernel");
        requireFusion(signature.size() == 5 && uint8_t(signature[0]) + (uint8_t(signature[1]) << 8) == int(count) &&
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
        requireFusion(count == 1 && (numericScalar(step.reads[0].type) || step.reads[0].type == "uint8") &&
                          library.parameter(base, 1) == name.substr(1),
                      "expected an explicit int64 or float64 conversion");
        library.bindBuiltin(kernel, name);
        bindScalarType(step.writes[0], name.substr(1));
        return;
    }
    bool equality = name == "_eq" || name == "_neq";
    if (!primitive(name)) {
        bindScalarType(step.writes[0], implementation(library, kernel, step));
        return;
    }
    library.bindBuiltin(kernel, name);
    bool unary = name == "_copy" || name == "_not" || name == "_neg";
    requireFusion(count == (unary ? 1u : 2u), "wrong arity for " + name);
    bool numeric = name == "_mul" || name == "_add" || name == "_sub" || name == "_neg" || name == "_div" ||
                   (isComparison(name) && !equality);
    string type = name == "_copy" || equality || numeric              ? step.reads[0].type
                  : name == "_and" || name == "_or" || name == "_not" ? "bool"
                                                                      : "int64";
    if (numeric) requireFusion(numericScalar(type), "expected numeric operands");
    for (size_t i = 0; i < count; ++i) bindScalarType(step.reads[i], type, -int(i + 1));
    string output = isComparison(name) ? "bool" : type;
    if (registered) requireFusion(accepts(library.parameter(base, 1), output), base + ": wrong primitive result");
    if (step.memberWrite)
        requireFusion(output == "int64", "integer map updates require an int64 result");
    else
        bindScalarType(step.writes[0], output);
}
}
