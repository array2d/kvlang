#include "compiler.hpp"
#include <architecture.h>
#include <bit>
#include <cerrno>
#include <kvlangxvalue/key.h>
#include <kvlangxvalue/kvlangxvalue.h>
#include <rwkernel_argument.h>
#include <llvm/Support/HashBuilder.h>
#include <llvm/Support/SHA256.h>

namespace v9 {
static_assert(std::endian::native == std::endian::little);

Library::Library(LayoutLibrary *source, Diagnostics &output)
    : diagnostics(output), space(kvlangLayoutSpace(source)), layout(source) {
    if (int status = kvspaceAnchorOf(space, "/lib/", 5, NULL, KVSPACE_TEXT_LITERAL, &library))
        throw runtime_error("/lib/: KVSpace anchor " + to_string(status));
}

kvspace_anchor_t Library::table(const string &path) const {
    if (!path.starts_with("/lib/")) throw runtime_error(path + ": expected /lib/ key");
    kvspace_anchor_t anchor;
    if (int status = kvspaceAnchorOf(space, path.data() + 5, path.size() - 5, &library, KVSPACE_TEXT_STRICT, &anchor))
        throw Failure("KVSpace anchor " + to_string(status), "layout-mismatch", path);
    return anchor;
}

Library::Record Library::read(const kvspace_anchor_t &directory, const void *key, uint64_t size,
                              kvspace_key_format_t format) const {
    uint64_t offset;
    int status = kvspaceResolveOffset(space, key, size, &directory, format, &offset);
    if (status == -ENOENT) return {};
    if (status) throw runtime_error("KVSpace resolve " + to_string(status));
    auto wire = kvspaceXvalueInProcessAddress(space) + offset;
    const uint8_t *type;
    auto length = kvlangXvalueAttrLangtype(wire, &type);
    if (!length) throw runtime_error("KVSpace value missing langtype");
    auto head = reinterpret_cast<const kvspaceXvalueHead *>(wire);
    return {string(reinterpret_cast<const char *>(type), length),
            string(reinterpret_cast<const char *>(wire + KVSPACE_XVALUE_HEAD_LEN), head->bodylen)};
}

const Library::Record &Library::definition(const string &key) const {
    if (!key.starts_with("/lib/")) throw runtime_error(key + ": expected /lib/ key");
    auto found = definitions.find(key);
    if (found != definitions.end()) return found->second;
    return definitions.emplace(key, read(library, key.data() + 5, key.size() - 5, KVSPACE_TEXT_STRICT)).first->second;
}

vector<string> Library::members(const string &base) const {
    vector<string> result;
    uint64_t bytes;
    auto list = [&](char *names, uint64_t size) {
        if (kvspaceList(space, base.data(), base.size(), &library, KVSPACE_TEXT_STRICT, names, size, &bytes, nullptr, nullptr))
            throw Failure("cannot list definitions", "invalid-path", "/lib/" + base);
    };
    list(nullptr, 0);
    vector<char> names(bytes);
    list(names.data(), names.size());
    for (size_t index = 0; index < bytes;) {
        string member(names.data() + index);
        index += member.size() + 1;
        result.push_back(std::move(member));
    }
    return result;
}

string Library::implementation(const string &name) const {
    char binding[RWKERNEL_BINDING_CAPACITY];
    uint64_t offset;
    int status = rwkernel_implementation(space, &library, name.c_str(), "c", RWKERNEL_CPU_ARCHITECTURE, binding, &offset);
    if (status == -ENOENT) return {};
    if (status) throw Failure("cannot resolve implementation " + to_string(status), "invalid-target", "/lib/" + name);
    return binding;
}

void Library::requireNative(const string &name) const {
    auto path = name + "/.isa";
    auto [kind, architecture] = read(library, path.data(), path.size(), KVSPACE_TEXT_STRICT);
    if (!kind.empty() && (kind != "[]char/utf8" || architecture != RWKERNEL_CPU_ARCHITECTURE))
        throw Unsupported("cannot fuse " + name + " bound to " + architecture + " for " RWKERNEL_CPU_ARCHITECTURE,
                          "/lib/" + path, "unsupported-architecture");
}

const ImplementationSources &Library::sources(const string &name) const {
    auto found = sourceTrees.find(name);
    if (found != sourceTrees.end()) return found->second;
    const auto binding = implementation(name);
    if (binding.empty()) throw Unsupported("no C implementation for " RWKERNEL_CPU_ARCHITECTURE, "/lib/" + name, "unsupported-architecture");
    auto root = name + "/.src" + binding.substr(name.size() + sizeof("/.implementation") - 1);
    ImplementationSources sources;
    auto &main = sources.main;
    auto symbol = name.substr(name.rfind('/') + 1);
    main = "/lib/" + root + "/" + symbol.substr(1) + ".c";
    if (!find(main)) throw Failure("missing main C source", "invalid-source", main);
    vector<string> pending{root + "/"};
    while (!pending.empty()) {
        auto base = std::move(pending.back());
        pending.pop_back();
        for (auto &member : members(base)) {
            auto key = base + member;
            if (member.ends_with('/')) pending.push_back(std::move(key));
            else sources.files.emplace("/lib/" + key, text("/lib/" + key));
        }
    }
    llvm::HashBuilder<llvm::SHA256, llvm::endianness::little> hash;
    hash.add(sources.files.at(main));
    size_t prefix = main.rfind('/') + 1;
    for (auto &[file, bytes] : sources.files)
        if (file != main) hash.add(llvm::StringRef(file).drop_front(prefix), bytes);
    sources.digest = hash.final();
    auto path = binding + "/target";
    uint64_t offset;
    if (kvspaceResolveOffset(space, path.data(), path.size(), &library, KVSPACE_TEXT_STRICT, &offset))
        throw Failure("implementation changed during analysis", "stale-entry", "/lib/" + path);
    auto wire = kvspaceXvalueInProcessAddress(space) + offset;
    auto total = kvspaceXvalueHeadTotalLen(reinterpret_cast<const kvspaceXvalueHead *>(wire));
    const uint8_t *digest;
    uint16_t length;
    if (kvspaceXvalueGetAttr(wire, total, RWKERNEL_ATTRIBUTE_SOURCE_DIGEST, &digest, &length) ||
        !std::ranges::equal(sources.digest, llvm::ArrayRef(digest, length)))
        throw Failure("C source tree differs from its registration", "source-mismatch", main.substr(0, prefix));
    return sourceTrees.emplace(name, std::move(sources)).first->second;
}

vector<string> Library::targets(const string &path, bool functionsOnly) const {
    if (!path.starts_with("/lib/") || path.contains("//") || path.contains('.'))
        throw Failure("expected a library directory", "invalid-path", path);
    vector<string> result, pending{path.substr(5)};
    while (!pending.empty()) {
        auto base = std::move(pending.back());
        pending.pop_back();
        for (auto &member : members(base)) {
            if (member == ".src" ||
                (!functionsOnly && member == ".implementation/" && !implementation(base.substr(0, base.size() - 1)).empty()))
                result.push_back("/lib/" + base.substr(0, base.size() - 1));
            else if (member.ends_with('/') && !member.starts_with('.'))
                pending.push_back(base + member);
        }
    }
    std::ranges::sort(result);
    if (result.empty()) throw Failure(functionsOnly ? "no rwfunc sources" : "no rwfunc sources or C implementations", "empty-library", path);
    return result;
}

Library::Record Library::coordinate(const kvspace_anchor_t &directory, int32_t row, int32_t column) const {
    int32_t values[] = {row, column};
    auto key = kvlangCoordinate(values);
    return read(directory, &key, 1, KVSPACE_KEY_SEGMENTS);
}

const Library::Record &Library::parameterRecord(const string &base, int32_t column) const {
    auto entry = parameters.find(base);
    if (entry == parameters.end())
        entry = parameters.emplace(base, Parameters{table(base + "/.param/"), {}}).first;
    auto &signature = entry->second;
    auto found = signature.columns.find(column);
    if (found != signature.columns.end()) return found->second;
    return signature.columns.emplace(column, coordinate(signature.directory, 0, column)).first->second;
}

bool Library::requiresInitialOutput(const string &base, int32_t column) const {
    auto &[kind, raw] = parameterRecord(base, column);
    return kind == "def langtype" && kvlangParameterReadsEntry(raw.at(0));
}

string Library::parameter(const string &base, int32_t column, const Operand *source) const {
    auto &[kind, raw] = parameterRecord(base, column);
    auto key = [&] { return base + "/.param/[0," + to_string(column) + "]"; };
    if (kind != "def langtype") throw Failure("expected def langtype", "layout-mismatch", key());
    auto end = raw.find('\0', 1);
    if (end == string::npos || end < 2) throw Failure("invalid parameter", "layout-mismatch", key());
    if (source && (uint8_t(raw[0]) != source->bits || raw.substr(1, end - 1) != source->type ||
                   raw.substr(end + 1) != source->name))
        throw Failure("parameter differs from source", "layout-mismatch", key());
    if (!source && (raw[0] & KVLANG_PARAMETER_OPTIONAL)) throw Unsupported("optional parameter requires a key binding", key());
    if (!source && (raw[0] & (KVLANG_PARAMETER_READ_WRITE | KVLANG_PARAMETER_CONDITIONAL_WRITE)))
        throw Unsupported("read/write or conditional output requires a key binding", key());
    return raw.substr(1, end - 1);
}

string Library::implementationTarget(const string &name) const {
    auto binding = implementation(name);
    if (binding.empty()) return {};
    string path = "/lib/" + binding + "/target";
    auto target = text(path);
    if (target != "compute" && target != "slot" && target != "host")
        throw Failure("unknown execution target " + target, "invalid-target", path);
    return target;
}

void Library::bindBuiltin(Kernel &kernel, const string &name) const {
    bool registered = find("/lib/" + name);
    auto dependency = registered ? implementation(name) : name;
    if (dependency.empty()) throw Unsupported("no C implementation for " RWKERNEL_CPU_ARCHITECTURE, "/lib/" + name, "unsupported-architecture");
    if (std::ranges::find(kernel.sources, dependency, &std::pair<string, int64_t>::first) != kernel.sources.end()) return;
    if (!registered) {
        kernel.sources.emplace_back(name, 0);
        return;
    }
    requireNative(name);
    static const std::map<string, const char *> builtins{
#include "rwkernel_entries.h"
    };
    int64_t timestamp = ctime(dependency);
    auto &digest = sources(name).digest;
    if (!builtins.contains(name) || std::memcmp(builtins.at(name), digest.data(), digest.size()))
        throw Unsupported("registered source differs from built-in semantics for " + name,
                          sources(name).main, "source-mismatch");
    kernel.sources.emplace_back(dependency, timestamp);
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

static void collectSource(void *context, uint32_t row, int32_t column, const char *name, size_t length,
                          const char *kind, size_t size, uint64_t bits, int32_t line, int32_t sourceColumn,
                          const char *characters, size_t bytes) {
    auto &function = *static_cast<Function *>(context);
    if (!row) {
        auto &parameters = column < 0 ? function.inputs : function.outputs;
        parameters.push_back({string(name, length), string(kind, size), bits});
        return;
    }
    auto &step = function.rows[row];
    if (!column) {
        step.line = line;
        step.column = sourceColumn;
        step.function = bits & 1;
        step.bindingFlags = bits & ~1u;
        step.target.assign(name, length);
        return;
    }
    auto &operands = column < 0 ? step.reads : step.writes;
    operands.push_back({string(name, length), string(kind, size), bits, string(characters, bytes)});
}

static void visitParameterAxis(auto &reads, auto &writes, auto visit) {
    int32_t column = 0;
    for (auto &slot : reads) visit(--column, slot);
    column = 0;
    for (auto &slot : writes) visit(++column, slot);
}

Function Library::function(const string &name) const {
    Function result;
    result.name = name;
    string base = "/lib/" + name;
    string key = base + "/.src";
    if (!find(key)) throw Unsupported("no rwfunc source declaration", key, "missing-rwfunc");
    const auto &target = definition(base + "/.target");
    result.requiresArtifact = !target.first.empty();
    if (result.requiresArtifact && (target.first != "[]char/utf8" ||
        !rwkernel_matches_architecture(RWKERNEL_CPU_ARCHITECTURE, target.second.data(), target.second.size())))
        throw Unsupported(name + " requires " + target.second + ", v9 targets " RWKERNEL_CPU_ARCHITECTURE,
                          base + "/.target", "unsupported-architecture");
    result.ctime = diagnostics.times[base] = ctime(name);
    const auto &source = definition(key);
    if (source.first != "[]char/utf8") throw Failure("expected []char/utf8", "invalid-source", key);
    char error[1024] = {};
    int candidate = kvlangLayoutVisitSource(layout, name.c_str(), source.second.data(), source.second.size(),
                                             &result, collectSource, error, sizeof error);
    if (candidate < 0) throw Failure(error, "invalid-source", key);
    result.loopCandidate = candidate;
    for (auto &[row, step] : result.rows)
        if (step.line)
            diagnostics.sourceLocations[instructionKey(name, row)] =
                key + ":" + to_string(step.line) + ":" + to_string(step.column);
    auto [kind, signature] = coordinate(table(base + "/.text/"), 0, 0);
    if (kind != "rwfunc" || signature.size() != 5 || number<uint16_t>(signature) != result.inputs.size() ||
        number<uint16_t>(signature, 2) != result.outputs.size())
        throw Failure("signature differs from " + key, "layout-mismatch", base + "/.text/[0,0]");
    if (signature[4]) throw Unsupported(name + " requires runtime dispatch for variadic reads", key, "runtime-dispatch");
    visitParameterAxis(result.inputs, result.outputs, [&](int32_t column, Operand &slot) {
        parameter(base, column, &slot);
        slot.name = "*[0," + to_string(column) + "]";
        if (slot.bits & KVLANG_PARAMETER_OPTIONAL) result.optional.insert(slot.name);
        if (kvlangParameterReadsEntry(slot.bits)) result.outputsNeedingInitialValues.insert(slot.name);
        if (slot.bits & KVLANG_PARAMETER_CONDITIONAL_WRITE) result.conditionalWrites.insert(slot.name);
    });
    std::set<uint32_t> reachable;
    vector<uint32_t> pending{1};
    while (!pending.empty()) {
        uint32_t row = pending.back();
        pending.pop_back();
        if (!reachable.insert(row).second) continue;
        auto &step = result.rows.at(row);
        if (step.function) {
            const auto &[kind, target] = definition("/lib/" + step.target + "/.text/@[2]int32:0,0");
            step.variadic = kind == "rwfunc" && target.size() == 5 && (target[4] & 1);
        }
        if (step.changesLangtype()) {
            const auto &local = step.writes.at(0);
            if (!scalar(local.type))
                throw Unsupported("local langtype " + local.type + " requires stack execution", instructionKey(name, row));
            result.localTypeCoordinates.try_emplace(local.name);
        }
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
    std::erase_if(result.rows, [&](const auto &item) { return !reachable.contains(item.first); });
    return result;
}

void Library::verifyPositions(const Function &function) const {
    auto &name = function.name;
    string base = "/lib/" + name;
    auto instructions = table(base + "/.text/");
    auto mismatch = [&](uint32_t row, int column) {
        return Failure("interpreter binding differs from " + base + "/.src", "layout-mismatch",
                       instructionKey(name, row, column));
    };
    for (auto &[row, step] : function.rows) {
        if (row > INT32_MAX) throw mismatch(row, 0);
        auto [kind, body] = coordinate(instructions, row, 0);
        if (kind != (step.function ? "rwfunc" : "rwkernel") || body.size() < 5 || uint8_t(body[4]) != step.bindingFlags ||
            body.substr(5) != step.target || number<uint16_t>(body) != step.reads.size() ||
            number<uint16_t>(body, 2) != step.writes.size())
            throw mismatch(row, 0);
        auto operand = [&](int column) -> Operand {
            auto [type, data] = coordinate(instructions, row, column);
            if (type == "rwkernel") {
                int32_t parameter;
                if (!kvlangSlotColumn(reinterpret_cast<const uint8_t *>(data.data()), data.size(), &parameter))
                    throw mismatch(row, column);
                if (parameter) data.insert(data.size() == 5 ? 5 : 6, "[0," + to_string(parameter) + "]");
                auto separator = data.find('\0', 5);
                return {data.substr(5, separator - 5),
                        separator == string::npos ? "" : data.substr(separator + 1)};
            }
            if (type == "bool" && data.size() == 1 && uint8_t(data[0]) <= 1)
                return {"", type, uint8_t(data[0])};
            if (type == "float32" && data.size() == 4)
                return {"", type, number<uint32_t>(data)};
            if ((type == "int64" || type == "float64") && data.size() == 8)
                return {"", type, number<uint64_t>(data)};
            if (scalar(type)) throw runtime_error(instructionKey(name, row, column) + ": malformed scalar");
            return {"", type, 0, data};
        };
        visitParameterAxis(step.reads, step.writes, [&](int32_t column, const Operand &slot) {
            if (operand(column) != slot) throw mismatch(row, column);
        });
    }
}

void Library::verifyDependencies(const Kernel &kernel) const {
    for (auto &[name, parent] : kernel.typeParents) {
        auto [type, bytes] = read(library, name.data(), name.size(), KVSPACE_TEXT_STRICT);
        if (type != "def langtype" || bytes != '\0' + parent + '\0')
            throw Failure("parent changed during compilation", "stale-entry", "/lib/" + name);
    }
    for (auto &[source, time] : kernel.sources) {
        auto marker = source.find("/.implementation/");
        if (marker != string::npos) {
            auto name = source.substr(0, marker);
            if (!kernel.standalone()) requireNative(name);
            if (implementation(name) != source)
                throw Failure("implementation changed during compilation", "stale-entry", "/lib/" + source);
        }
        auto path = time ? source + "/‥ctime" : source;
        auto [type, bytes] = read(library, path.data(), path.size(), KVSPACE_TEXT_STRICT);
        if (!time ? !type.empty() : type != "int64" || bytes.size() != sizeof time || number<int64_t>(bytes) != time)
            throw runtime_error(source + ": changed during compilation");
    }
}
}
