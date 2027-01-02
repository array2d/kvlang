#include "compiler.hpp"
#include <cerrno>
#include <charconv>
#include <chrono>
#include <kvlangxvalue/key.h>
#include <kvlangxvalue/kvlangxvalue.h>
#include <rwkernel_argument.h>
#include <llvm/Support/HashBuilder.h>
#include <llvm/Support/SHA256.h>
#include <llvm/TargetParser/Host.h>

namespace v9 {
template <class T> static void append(Bytes &bytes, T value) {
    auto first = reinterpret_cast<const uint8_t *>(&value);
    bytes.insert(bytes.end(), first, first + sizeof value);
}

static constexpr size_t compilationAttribute = 3 + RWKERNEL_DIGEST_LENGTH;

std::array<uint8_t, 32> Library::compilationDigest(const Kernel &kernel, const uint8_t *wire) const {
    llvm::HashBuilder<llvm::SHA256, llvm::endianness::little> hash;
    hash.add(V9_COMPILER_DIGEST, llvm::sys::getDefaultTargetTriple(), kernel.name);
    hash.addRange(kernel.exits);
    if (!kernel.standalone() && kernel.functions.front().frameWords)
        hash.add(diagnostics.recursiveBudget.has_value(), diagnostics.recursiveBudget.value_or(0));
    hash.addRange(kernel.sources);
    hash.addRange(kernel.typeParents);
    for (auto &function : kernel.functions) {
        hash.add(function.name, function.entry, definition("/lib/" + function.name + "/.src"));
        for (auto &input : function.inputs) hash.add(input.bits);
        for (auto &output : function.outputs) hash.add(output.bits);
        if (kernel.region() && &function == &kernel.functions.front()) {
            for (auto &operand : function.inputs) hash.add(operand.name, operand.type);
            for (auto &operand : function.outputs) hash.add(operand.name, operand.type);
            hash.addRange(function.outputsNeedingInitialValues);
            hash.addRange(function.recovery);
            hash.addRange(function.optional);
            for (auto &[row, step] : function.rows) hash.add(row, step.target, llvm::ArrayRef(step.successors));
        }
    }
    for (auto &entry : kernel.implementations) {
        hash.add(entry.name, entry.result, entry.unionResult);
        hash.addRange(entry.inputs);
        for (int column = -int(entry.inputs.size()); column <= 1; ++column)
            if (column) hash.add(parameterRecord("/lib/" + entry.name, column));
        hash.addRange(entry.source.files);
    }
    auto head = reinterpret_cast<const kvspaceXvalueHead *>(wire);
    auto attributes = kvspaceXvalueHeadAttrsLen(head) - compilationAttribute;
    hash.add(llvm::ArrayRef(wire + KVSPACE_XVALUE_HEAD_LEN, head->bodylen));
    hash.add(llvm::ArrayRef(kvspaceXvalueHeadAttrs(wire), attributes));
    auto architecture = kernel.name + "/.isa";
    hash.add(read(library, architecture.data(), architecture.size(), KVSPACE_TEXT_STRICT));
    if (!kernel.region()) {
        auto &name = kernel.name;
        hash.add(read(library, name.data(), name.size(), KVSPACE_TEXT_STRICT));

        auto directory = name + "/.param/";
        kvspace_anchor_t anchor;
        int status = kvspaceAnchorOf(space, directory.data(), directory.size(), &library, KVSPACE_TEXT_STRICT, &anchor);
        if (status && status != -ENOENT) throw runtime_error(name + ": invalid parameter directory");
        hash.add(status);
        if (!status) {
            int inputs = kernel.standalone() ? kernel.implementations.front().inputs.size() : kernel.functions.front().inputs.size();
            int outputs = kernel.standalone() ? 1 : kernel.functions.front().outputCount();
            for (int column = -inputs; column <= outputs; ++column)
                if (column) hash.add(coordinate(anchor, 0, column));
        }
    }
    return hash.final();
}

string Kernel::artifact() const {
    return "/lib/" + name + "/" RWKERNEL_CPU_PATH;
}

bool Library::reusable(const Kernel &kernel) const {
    auto key = kernel.artifact().substr(5);
    uint64_t offset;
    int status = kvspaceResolveOffset(space, key.data(), key.size(), &library, KVSPACE_TEXT_STRICT, &offset);
    if (status == -ENOENT) return false;
    if (status) throw runtime_error(kernel.name + ": artifact lookup " + to_string(status));
    const auto *wire = kvspaceXvalueInProcessAddress(space) + offset;
    auto head = reinterpret_cast<const kvspaceXvalueHead *>(wire);
    const uint8_t *digest;
    uint16_t length;
    auto total = kvspaceXvalueHeadTotalLen(head);
    if (kvspaceXvalueGetAttr(wire, total, RWKERNEL_ATTRIBUTE_COMPILATION_DIGEST, &digest, &length) ||
        length != RWKERNEL_DIGEST_LENGTH || digest + length != wire + total) return false;
    auto expected = compilationDigest(kernel, wire);
    if (!std::ranges::equal(expected, llvm::ArrayRef(digest, length))) return false;
    verifyDependencies(kernel);
    return true;
}

void Library::publish(const Kernel &kernel, const MachineCode &code) const {
    string key = kernel.artifact();
    Bytes attributes;
    auto attribute = [&](uint8_t tag, const auto &bytes) {
        if (bytes.empty()) return;
        if (attributes.size() + 3 + bytes.size() > UINT16_MAX)
            throw runtime_error(key + ": attributes too long");
        attributes.push_back(tag);
        append(attributes, uint16_t(bytes.size()));
        attributes.insert(attributes.end(), bytes.begin(), bytes.end());
    };
    attribute(KVLANG_XVALUE_ATTR_TAG_LANGTYPE, "[" + to_string(code.bytes.size()) + "]uint8");
    attribute(RWKERNEL_ATTRIBUTE_ARCHITECTURE, code.architecture);
    auto now = std::chrono::system_clock::now().time_since_epoch();
    Bytes publication;
    append(publication, int64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(now).count()));
    attribute(RWKERNEL_ATTRIBUTE_PUBLICATION, publication);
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
        append(signature, uint16_t(entry.outputCount()));
        signature.push_back(code.canFail | RWKERNEL_BOUND_FRAME |
                            (entry.frameWords ? RWKERNEL_RECURSIVE : 0));
        if (entry.frameWords) {
            Bytes frame;
            append(frame, entry.frameWords);
            append(frame, entry.depthInput);
            attribute(RWKERNEL_ATTRIBUTE_FRAME_LAYOUT, frame);
        }
        auto slot = [&](const Operand &operand, uint8_t type) {
            if (entry.optional.contains(operand.name)) type |= RWKERNEL_OPTIONAL;
            if (entry.outputsNeedingInitialValues.contains(operand.name)) type |= RWKERNEL_INPLACE_SCALAR;
            signature.push_back(type);
        };
        for (const auto &input : entry.inputs) {
            auto type = input.scalarView ? input.scalarView : loopInput(input.type);
            if (input.measurement == Measurement::Bytes) type = RWKERNEL_BODY_LENGTH;
            if (input.measurement == Measurement::PackedBits) type = RWKERNEL_PACKED_BITS;
            if (input.name.starts_with("[0,")) type = RWKERNEL_ISNULLPTR;
            slot(input, type);
        }
        for (size_t index = 0; index < entry.outputCount(); ++index) {
            auto &output = entry.outputs[index];
            auto type = loopInput(output.type);
            if (type == RWKERNEL_UTF32_VIEW) type = RWKERNEL_WRITE_TEXT;
            if (type == RWKERNEL_READ_ARRAY)
                type = entry.outputsNeedingInitialValues.contains(output.name) ? RWKERNEL_INPLACE_ARRAY : RWKERNEL_WRITE_ARRAY;
            slot(output, type);
        }
        if (!entry.exactInputs.empty()) {
            Bytes exact;
            for (const auto &input : entry.inputs) exact.push_back(entry.exactInputs.contains(input.name));
            attribute(RWKERNEL_ATTRIBUTE_EXACT_INPUTS, exact);
        }
        for (auto row : entry.tail) append(tail, row);
    }
    attribute(RWKERNEL_ATTRIBUTE_SIGNATURE, signature);
    for (auto &[source, time] : kernel.sources) {
        append(sources, time);
        sources.insert(sources.end(), source.begin(), source.end());
        sources.push_back(0);
    }
    attribute(RWKERNEL_ATTRIBUTE_SOURCE_CTIMES, sources);
    Bytes parents;
    for (auto &[name, parent] : kernel.typeParents) {
        parents.insert(parents.end(), name.begin(), name.end());
        parents.push_back(0);
        parents.insert(parents.end(), parent.begin(), parent.end());
        parents.push_back(0);
    }
    attribute(RWKERNEL_ATTRIBUTE_TYPE_PARENTS, parents);
    attribute(RWKERNEL_ATTRIBUTE_TAIL_CALLS, tail);
    if (kernel.region()) {
        auto &entry = kernel.functions.front();
        append(bindings, *kernel.exits.begin());
        append(bindings, uint16_t(entry.recovery.size()));
        auto bind = [&](const Operand &operand) {
            std::string_view name = operand.name;
            if (name.starts_with("*[0,")) name.remove_prefix(1);
            bool directory = name.ends_with('/');
            if (directory) name.remove_suffix(1);
            kvspace_segment_t member{name.data(), name.size(), KVSPACE_STRING, directory};
            int32_t values[2] = {};
            if (name.starts_with("[0,")) {
                if (name.size() < 5) throw runtime_error(key + ": invalid parameter " + operand.name);
                auto end = name.data() + name.size() - 1;
                auto result = std::from_chars(name.data() + 3, end, values[1]);
                if (*end != ']' || result.ec != std::errc() || result.ptr != end || !kvlangValidParameterColumn(values[1]))
                    throw runtime_error(key + ": invalid parameter " + operand.name);
                member = kvlangCoordinate(values);
            }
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
        attribute(RWKERNEL_ATTRIBUTE_REGION_BINDINGS, bindings);
    }
    attribute(RWKERNEL_ATTRIBUTE_MATH_FUNCTIONS, code.math);
    if (code.cacheable) attribute(RWKERNEL_ATTRIBUTE_COMPILATION_DIGEST, std::array<uint8_t, RWKERNEL_DIGEST_LENGTH>{});
    verifyDependencies(kernel);
    auto relative = key.substr(5);
    uint64_t offset;
    int status = kvspaceResolveOffset(space, relative.data(), relative.size(), &library, KVSPACE_TEXT_STRICT, &offset);
    if (!status) {
        const auto *existing = kvspaceXvalueInProcessAddress(space) + offset;
        auto total = kvspaceXvalueHeadTotalLen(reinterpret_cast<const kvspaceXvalueHead *>(existing));
        const uint8_t *target;
        uint16_t length;
        if (kvspaceXvalueGetAttr(existing, total, RWKERNEL_ATTRIBUTE_ARCHITECTURE, &target, &length) ||
            std::string_view(reinterpret_cast<const char *>(target), length) != code.architecture)
            throw runtime_error(key + ": architecture collision");
    } else if (status != -ENOENT) throw runtime_error(key + ": artifact lookup " + to_string(status));
    if (kernel.region()) {
        auto directory = kernel.name + "/";
        status = kvspaceMakeIndex(space, directory.data(), directory.size(), &library, KVSPACE_TEXT_STRICT);
        if (status) throw runtime_error(key + ": region directory " + to_string(status));
    } else if (!kernel.standalone()) {
        char error[1024] = {};
        if (kvlangLayoutPublishDefinition(layout, kernel.name.c_str(), kernel.functions.front().name.c_str(),
                                          error, sizeof error))
            throw runtime_error(error);
    }
    status = kvspaceRealloc(space, relative.data(), relative.size(), &library, KVSPACE_TEXT_STRICT,
                            code.bytes.size(), attributes.size(), &offset);
    if (status) throw runtime_error(key + ": KVSpace allocation " + to_string(status));
    auto wire = kvspaceXvalueInProcessAddress(space) + offset;
    auto body = wire + KVSPACE_XVALUE_HEAD_LEN;
    std::memcpy(body, code.bytes.data(), code.bytes.size());
    std::memcpy(body + code.bytes.size(), attributes.data(), attributes.size());
    auto selector = kernel.name + "/.isa";
    if (!kvlangXvalueNewAt(space, selector.c_str(), &library, reinterpret_cast<const uint8_t *>(code.architecture.data()),
                            code.architecture.size(), "[]char/utf8"))
        throw runtime_error(key + ": cannot select target architecture");
    if (code.cacheable) {
        auto digest = compilationDigest(kernel, wire);
        std::memcpy(body + code.bytes.size() + attributes.size() - digest.size(), digest.data(), digest.size());
    }
}
}
