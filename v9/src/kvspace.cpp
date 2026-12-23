#include "compiler.hpp"
#include <bit>
#include <cerrno>
#include <kvlangxvalue/kvlangxvalue.h>
#include <rwkernel_argument.h>

namespace v9 {
static_assert(std::endian::native == std::endian::little);

Library::Library(const string &connection) : space(kvspaceConnect(connection.c_str())) {
    if (!space) throw runtime_error("KVSpace connection failed");
    if (int status = kvspaceAnchorOf(space, "/lib/", 5, NULL, KVSPACE_TEXT_LITERAL, &library)) {
        kvspaceClose(space);
        throw runtime_error("/lib/: KVSpace anchor " + to_string(status));
    }
}

Library::~Library() {
    kvspaceClose(space);
}

Library::Record Library::read(const kvspace_anchor_t &directory, const string &suffix) const {
    uint64_t offset;
    int status = kvspaceResolveOffset(space, suffix.data(), suffix.size(), &directory, KVSPACE_TEXT_STRICT, &offset);
    if (status == -ENOENT) return {};
    if (status) throw runtime_error(suffix + ": KVSpace resolve " + to_string(status));
    auto wire = kvspaceXvalueInProcessAddress(space) + offset;
    const uint8_t *type;
    auto length = kvlangXvalueAttrLangtype(wire, &type);
    if (!length) throw runtime_error(suffix + ": missing langtype");
    auto head = reinterpret_cast<const kvspaceXvalueHead *>(wire);
    return {string(reinterpret_cast<const char *>(type), length),
            string(reinterpret_cast<const char *>(wire + KVSPACE_XVALUE_HEAD_LEN), head->bodylen)};
}

const Library::Record &Library::definition(const string &key) const {
    if (!key.starts_with("/lib/")) throw runtime_error(key + ": expected /lib/ key");
    auto found = definitions.find(key);
    if (found != definitions.end()) return found->second;
    return definitions.emplace(key, read(library, key.substr(5))).first->second;
}

bool Library::find(const string &key) const {
    return !definition(key).first.empty();
}

string Library::text(const string &key, const string &expected) const {
    auto &[type, bytes] = definition(key);
    if (type.empty()) throw runtime_error(key + ": absent from KVSpace");
    if (type != expected) throw runtime_error(key + ": expected " + expected);
    return bytes;
}

template <class T> static T number(const string &bytes, size_t start = 0) {
    T value;
    if (start + sizeof value > bytes.size()) throw runtime_error("short KVSpace value");
    std::memcpy(&value, bytes.data() + start, sizeof value);
    return value;
}

int64_t Library::ctime(const string &name) const {
    return number<int64_t>(text("/lib/" + name + "/‥ctime", "int64"));
}

Function Library::function(const string &name) const {
    Function result;
    result.name = name;
    result.ctime = ctime(name);
    string base = "/lib/" + name;
    kvspace_anchor_t instructions;
    auto directory = name + "/.text/";
    if (int status = kvspaceAnchorOf(space, directory.data(), directory.size(), &library, KVSPACE_TEXT_STRICT, &instructions))
        throw runtime_error(base + "/.text/: KVSpace anchor " + to_string(status));
    auto [kind, signature] = read(instructions, "[0,0]");
    if (kind != "rwfunc") throw runtime_error(base + "/.text/[0,0]: expected rwfunc");
    if (signature.size() != 5 || signature[4]) throw Unsupported(base + ": expected fixed rwfunc");
    auto parameter = [&](int column) {
        string slot = "[0," + to_string(column) + "]";
        return Operand{"*" + slot, text(base + "/.param/" + slot, "def langtype")};
    };
    for (int i = 1; i <= number<uint16_t>(signature); ++i) result.inputs.push_back(parameter(-i));
    for (int i = 1; i <= number<uint16_t>(signature, 2); ++i) result.outputs.push_back(parameter(i));
    vector<uint32_t> pending{1};
    while (!pending.empty()) {
        uint32_t row = pending.back();
        pending.pop_back();
        if (result.rows.contains(row)) continue;
        string prefix = "[" + to_string(row) + ",";
        auto [kind, body] = read(instructions, prefix + "0]");
        if ((kind != "rwfunc" && kind != "rwkernel") || body.size() < 5)
            throw runtime_error(base + "/.text/" + prefix + "0]: invalid instruction");
        auto &step = result.rows[row];
        step.function = kind == "rwfunc";
        step.variadic = body[4];
        step.target = body.substr(5);
        auto operand = [&](int column) -> Operand {
            auto [type, data] = read(instructions, prefix + to_string(column) + "]");
            if (type == "rwkernel" && data.starts_with(string(5, 0))) {
                auto separator = data.find('\0', 5);
                return {data.substr(5, separator - 5),
                        separator == string::npos ? "" : data.substr(separator + 1)};
            }
            if (type == "bool" && data.size() == 1 && uint8_t(data[0]) <= 1)
                return {"", type, uint8_t(data[0])};
            if ((type == "int64" || type == "float64") && data.size() == 8)
                return {"", type, number<uint64_t>(data)};
            if (scalar(type)) throw runtime_error(base + "/.text/" + prefix + to_string(column) + "]: malformed scalar");
            return {"", type};
        };
        for (int i = 1; i <= number<uint16_t>(body); ++i) step.reads.push_back(operand(-i));
        for (int i = 1; i <= number<uint16_t>(body, 2); ++i) step.writes.push_back(operand(i));
        auto jump = [&](size_t index) {
            auto &target = step.reads.at(index);
            if (!target.name.empty() || target.type != "int64" || !target.bits || target.bits > INT32_MAX)
                throw runtime_error(base + ": invalid branch target");
            return uint32_t(target.bits);
        };
        if (!step.function && step.target == "_goto")
            step.successors = {jump(0)};
        else if (!step.function && step.target == "_branch")
            step.successors = {jump(1), jump(2)};
        else if (step.function || step.target != "_return")
            step.successors = {row + 1};
        pending.insert(pending.end(), step.successors.begin(), step.successors.end());
    }
    return result;
}

template <class T> static void append(Bytes &bytes, T value) {
    auto first = reinterpret_cast<const uint8_t *>(&value);
    bytes.insert(bytes.end(), first, first + sizeof value);
}

void Library::publish(const Kernel &kernel, const MachineCode &code) const {
    string key = "/rwkernel/llvm/" + kernel.name;
    Bytes attributes;
    auto attribute = [&](uint8_t tag, const auto &bytes) {
        if (bytes.empty()) return;
        if (attributes.size() + 3 + bytes.size() > UINT16_MAX)
            throw runtime_error(key + ": attributes too long");
        attributes.push_back(tag);
        append(attributes, uint16_t(bytes.size()));
        attributes.insert(attributes.end(), bytes.begin(), bytes.end());
    };
    attribute(1, "[" + to_string(code.bytes.size()) + "]uint8");
    attribute(3, code.architecture);
    Bytes signature, sources, tail, bindings;
    if (kernel.standalone()) {
        auto &entry = kernel.implementations.front();
        append(signature, uint16_t(entry.inputs.size()));
        append(signature, uint16_t(1));
        signature.push_back(code.canFail);
        for (auto &input : entry.inputs) signature.push_back(argumentMask(input));
        signature.push_back(argumentMask(entry.result));
    } else {
        auto &entry = kernel.functions.front();
        append(signature, uint16_t(entry.inputs.size()));
        append(signature, uint16_t(entry.outputs.size()));
        signature.push_back(code.canFail);
        for (const auto &input : entry.inputs) signature.push_back(loopInput(input.type));
        for (const auto &output : entry.outputs)
            signature.push_back(output.name == entry.range.array ? RWKERNEL_INPLACE_ARRAY : scalar(output.type));
        for (auto row : entry.tail) append(tail, row);
    }
    attribute(4, signature);
    for (auto &[source, time] : kernel.sources) {
        append(sources, time);
        sources.insert(sources.end(), source.begin(), source.end());
        sources.push_back(0);
    }
    attribute(5, sources);
    attribute(6, tail);
    if (kernel.exit) {
        auto &entry = kernel.functions.front();
        append(bindings, kernel.exit);
        auto bind = [&](const Operand &operand) {
            std::string_view name = operand.name;
            if (name.starts_with("*[0,")) name.remove_prefix(1);
            kvspace_segment_t member{name.data(), name.size(), KVSPACE_STRING, 0};
            uint64_t length;
            if (kvspaceKeyEncode(&member, 1, nullptr, KVSPACE_KEY_SEGMENTS, nullptr, 0, &length) ||
                length > UINT16_MAX || operand.type.size() > UINT16_MAX)
                throw runtime_error(key + ": invalid region slot " + operand.name);
            append(bindings, uint16_t(length));
            append(bindings, uint16_t(operand.type.size()));
            auto start = bindings.size();
            bindings.resize(start + length);
            if (kvspaceKeyEncode(&member, 1, nullptr, KVSPACE_KEY_SEGMENTS, bindings.data() + start, length, &length))
                throw runtime_error(key + ": cannot encode " + operand.name);
            bindings.insert(bindings.end(), operand.type.begin(), operand.type.end());
        };
        for (auto &input : entry.inputs) bind(input);
        for (auto &output : entry.outputs) bind(output);
        attribute(7, bindings);
    }
    if (kernel.standalone()) attribute(8, code.math.empty() ? string("c") : "c:" + code.math);
    for (auto &[source, time] : kernel.sources) {
        auto [type, bytes] = read(library, source + "/‥ctime");
        if (type != "int64" || bytes.size() != sizeof time || number<int64_t>(bytes) != time)
            throw runtime_error(source + ": changed during compilation");
    }
    if (int status = kvspaceMakeIndex(space, "/rwkernel/llvm/", strlen("/rwkernel/llvm/"), NULL, KVSPACE_TEXT_LITERAL))
        throw runtime_error("/rwkernel/llvm/: KVSpace index " + to_string(status));
    auto wire = kvlangxvalueNew(space, key.c_str(), code.bytes.size(), attributes.size());
    if (!wire) throw runtime_error(key + ": KVSpace allocation failed");
    auto body = wire + KVSPACE_XVALUE_HEAD_LEN;
    std::memcpy(body, code.bytes.data(), code.bytes.size());
    std::memcpy(body + code.bytes.size(), attributes.data(), attributes.size());
}
}
