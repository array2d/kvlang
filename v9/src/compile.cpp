#include "fusion/analysis.hpp"
#include <rwkernel_argument.h>

namespace v9 {
static std::map<string, string> parameterTypes(Function &function, bool region) {
    std::map<string, string> types;
    for (const auto &input : function.inputs) types[input.name] = input.type;
    for (auto &output : function.outputs) {
        if (output.type == "[]char/utf32") {
            requireFusion(!region && !function.outputsNeedingInitialValues.contains(output.name), "text results require a separate output key");
            continue;
        }
        if (loopInput(output.type) == RWKERNEL_READ_ARRAY) {
            requireFusion(std::ranges::none_of(
                              function.rows,
                              [&](const auto &row) { return row.second.function && row.second.target == function.name; }),
                          "cannot suspend a writable array across recursive calls");
            if (region || function.outputsNeedingInitialValues.contains(output.name)) types[output.name] = output.type;
            continue;
        }
        if ((region && rwkernel_group_binding(loopInput(output.type))) ||
            (function.recovery.contains(output.name) && output.type == "char/utf32"))
            types[output.name] = output.type;
        else {
            requireFusion(scalar(output.type) || (function.recovery.contains(output.name) && localScalar(output)),
                          "unsupported scalar " + output.type);
            if (function.outputsNeedingInitialValues.contains(output.name)) types[output.name] = output.type;
        }
    }
    return types;
}

static void bindCallArguments(const Library &library, Kernel &kernel, const Function &function, const Function &callee, Instruction &step) {
    requireFusion(step.reads.size() == callee.inputs.size() && step.writes.size() == callee.outputs.size(),
                  "wrong argument count for " + step.target);
    auto bind = [&](Operand &argument, const Operand &parameter, int column) {
        if (step.target == function.name && column < 0 && readView(parameter.type))
            requireFusion(argument.name == parameter.name && !argument.isMember(),
                          "recursive calls must preserve the original read-only key in " + parameter.name);
        if (argument.name == "_" && !callee.optional.contains(parameter.name))
            throw Failure("only optional parameters allow _", "missing-binding", {}, column);
        if (column > 0 && parameter.type == "[]char/utf32" && (argument.name == "_" || argument.type == parameter.type))
            return;
        if (column > 0 && loopInput(parameter.type) == RWKERNEL_READ_ARRAY) {
            auto slot = std::ranges::find(function.outputs, argument.name, &Operand::name);
            requireFusion(!kernel.region() && !argument.isMember() && slot != function.outputs.end() && slot->type == parameter.type,
                          "array results must forward an original output with the same shape and type");
            argument.type = slot->type;
            return;
        }
        if (column < 0 && (parameter.measurement != Measurement::None || loopInput(parameter.type) == RWKERNEL_BODY_LENGTH)) {
            auto unit = parameter.measurement == Measurement::PackedBits ? Measurement::PackedBits : Measurement::Bytes;
            library.bindMeasurement(kernel, argument, parameter.type, unit);
            return;
        }
        if (column < 0 && !argument.type.empty() && !loopInput(argument.type) && argument.name != "_" &&
            (parameter.scalarView || scalar(parameter.type))) {
            library.checkReadType(kernel, argument, parameter.type);
            argument.scalarView = parameter.scalarView ? parameter.scalarView : scalar(parameter.type);
            return;
        }
        if (column < 0 && readView(parameter.type)) {
            if (argument.name == "_" || argument.type == parameter.type) return;
            requireFusion(argument.type.starts_with('['), "expected a compatible array view for " + step.target);
            library.checkReadType(kernel, argument, parameter.type);
            return;
        }
        bindScalarType(argument, parameter.type, column);
    };
    for (size_t i = 0; i < step.reads.size(); ++i) bind(step.reads[i], callee.inputs[i], -int(i + 1));
    if (step.memberWrite) {
        requireFusion(callee.outputs.front().type == "int64" && callee.writesAtReturn && callee.unprovenWrites.empty() &&
                          callee.optional.empty() && !callee.frameWords &&
                          std::ranges::all_of(callee.inputs, [](const Operand &input) { return scalar(input.type); }),
                      "member destination requires a single scalar result written at return");
    } else {
        for (size_t i = 0; i < step.writes.size(); ++i) bind(step.writes[i], callee.outputs[i], int(i + 1));
    }
}

static void bindResults(const Function &function, Instruction &step, std::map<string, string> &types) {
    if (step.target == "ndarray/_shape") {
        const auto &source = function.bindingSlot(step.reads.front()).name;
        requireFusion(function.outputsNeedingInitialValues.contains(source) ||
                          std::ranges::any_of(function.inputs, [&](const auto &input) { return input.name == source; }),
                      "shape requires an array bound to the original key");
        const auto &shape = step.writes.front();
        requireFusion(types.emplace(shape.name, shape.type).first->second == shape.type, "shape type mismatch");
        return;
    }
    if (step.target == "ndarray/_set" || step.memberWrite) return;
    for (auto &write : step.writes) {
        requireFusion(!write.name.empty() && !write.name.starts_with("*[0,-"), "invalid write " + write.name);
        if (step.function && (write.type == "[]char/utf32" || loopInput(write.type) == RWKERNEL_READ_ARRAY)) {
            requireFusion(types.emplace(write.name, write.type).first->second == write.type, "result view type mismatch");
            continue;
        }
        if (write.name.starts_with("*")) {
            auto output = std::ranges::find(function.outputs, write.name, &Operand::name);
            requireFusion(output != function.outputs.end(), "nonlocal write " + write.name);
            bindScalarType(write, output->type);
        }
        if (function.localTypeCoordinates.contains(write.name)) bindScalarType(write, write.type);
        else if (write.name != "_") bindScalarType(write, types.emplace(write.name, write.type).first->second);
    }
}

static void bindCopyTypes(const Kernel &kernel, Function &function) {
    auto requireExact = [&](const Operand &operand) {
        if (!operand.isMember() && std::ranges::find(function.inputs, operand.name, &Operand::name) != function.inputs.end())
            function.exactInputs.insert(operand.name);
    };
    for (const auto &[row, step] : function.rows)
        if (!step.function && step.target == "_copy") requireExact(step.reads.front());
    size_t previous;
    do {
        previous = function.exactInputs.size();
        for (const auto &[row, step] : function.rows) {
            if (!step.function) continue;
            const auto &callee = *std::ranges::find(kernel.functions, step.target, &Function::name);
            for (size_t index = 0; index < step.reads.size(); ++index) {
                const auto &parameter = callee.inputs[index], &argument = step.reads[index];
                if (!callee.exactInputs.contains(parameter.name) || argument.name == "_") continue;
                if (argument.type != parameter.type)
                    throw Unsupported(step.target + " copies " + parameter.type + " but the original key is " + argument.type,
                                      instructionKey(function.name, row, -int(index + 1)));
                requireExact(argument);
            }
        }
    } while (function.exactInputs.size() != previous);
}

static void selectInputViews(Function &function) {
    for (auto &input : function.inputs) {
        if (scalar(input.type) || loopInput(input.type) == RWKERNEL_BODY_LENGTH) continue;
        vector<Operand *> measurements;
        bool content = false;
        for (auto &[row, step] : function.rows) {
            for (auto &read : step.reads) {
                if (read.name != input.name) continue;
                if (read.scalarView) input.scalarView = read.scalarView;
                if (read.measurement != Measurement::None && !read.isMember()) measurements.push_back(&read);
                else content = true;
            }
        }
        if (!content && !measurements.empty()) {
            bool packed = std::ranges::any_of(measurements, [](auto value) { return value->measurement != Measurement::Bytes; });
            input.measurement = packed ? Measurement::PackedBits : Measurement::Bytes;
            for (auto value : measurements)
                value->measurement = value->measurement == input.measurement ? Measurement::None : Measurement::BitsToBytes;
        } else {
            requireFusion(input.scalarView || loopInput(input.type), "unsupported input " + input.type + " requires its concrete value");
            for (auto value : measurements) value->scalarView = input.scalarView;
        }
    }
}

static void lower(const Library &library, Kernel &kernel, Function &function, std::set<string> &active) {
    active.insert(function.name);
    kernel.sources.emplace_back(function.name, function.ctime);
    bool region = kernel.region() && &function == &kernel.functions.front();
    auto types = parameterTypes(function, region);
    for (auto &[row, step] : function.rows) {
        try {
            if (step.changesLangtype()) continue;
            if (step.variadic) throw Unsupported(step.target + " requires runtime dispatch for variadic reads", {}, "runtime-dispatch");
            bool text = step.utf32Access();
            bool length = step.target == "xvalue/_bodylen";
            bool member = step.target == "kvlang/_resolvekey" || step.implementation == integerMemberLookup;
            if (step.memberWrite) {
                auto &output = step.writes.front();
                const auto &group = function.bindingSlot(output);
                requireFusion(region && function.outputGroup(group.name),
                              "map updates require a bound output group and a recovery point");
                if (&group != &output) bindGroupField(library, output, group, 1);
            }
            if (!step.function && !member && !text && !length && !primitive(step.target) && !numericConversion(step.target) &&
                !arrayRead(step.target) && step.target != "ndarray/_set")
                requireCompute(library, step.target);
            for (size_t index = 0; index < step.reads.size(); ++index) {
                auto &input = step.reads[index];
                if (step.target == "_isnullptr") {
                    auto slot = region && types.contains(input.name) ? input.name : "*" + input.name;
                    requireFusion(std::ranges::find(function.inputs, slot, &Operand::name) != function.inputs.end() ||
                                      std::ranges::find(function.outputs, slot, &Operand::name) != function.outputs.end(),
                                  "isnullptr requires a parameter slot");
                    continue;
                }
                if ((step.function && input.name == "_") || ((step.function || length) && utf32Literal(input))) continue;
                const auto &slot = function.bindingSlot(input);
                if (&slot != &input) {
                    if (!input.isMember()) bindGroupField(library, input, slot, -int(index + 1));
                    continue;
                }
                if (text) continue;
                if (((step.function || length) && !input.type.empty() && !scalar(input.type)) ||
                    (member && index == 0 && rwkernel_map_binding(loopInput(input.type)))) {
                    requireFusion(types.contains(input.name) && types.at(input.name) == input.type,
                                  "view needs a matching bound input");
                    continue;
                }
                if (arrayRead(step.target) && index == 0) {
                    requireFusion(types.contains(input.name) && types.at(input.name) == input.type, "array type mismatch");
                    continue;
                }
                if (types.contains(input.name))
                    bindScalarType(input, types.at(input.name), -int(index + 1));
                else
                    bindScalarType(input, input.type, -int(index + 1));
            }
            if (text) {
                analyzeTextAccess(library, kernel, step, types);
                continue;
            }
            if (member) {
                analyzeMapMember(library, kernel, step);
            } else if (!step.function) {
                if (region && step.target == "ndarray/_set" && step.writes.size() == 1) {
                    auto &array = step.writes.front();
                    const auto &root = function.bindingSlot(array);
                    if (&root != &array) bindGroupField(library, array, root, 1);
                }
                analyzeOperation(library, kernel, step);
            } else {
                requireFusion(step.target == function.name || !active.contains(step.target),
                              "mutual recursion through " + step.target);
                auto child = std::ranges::find(kernel.functions, step.target, &Function::name);
                if (child == kernel.functions.end()) {
                    auto &callee = kernel.functions.emplace_back(foldMembers(library, library.function(step.target)));
                    lower(library, kernel, callee, active);
                    child = std::ranges::find(kernel.functions, step.target, &Function::name);
                }
                bindCallArguments(library, kernel, function, *child, step);
            }
            bindResults(function, step, types);
        } catch (Failure &failure) {
            if (failure.location.empty()) {
                failure.location = instructionKey(function.name, row, failure.column);
                if (failure.column || step.function)
                    failure.notes.push_back({instructionKey(function.name, row), "while checking " + step.target});
            } else {
                failure.notes.push_back({instructionKey(function.name, row), "called " + step.target + " here"});
            }
            throw;
        }
    }
    bindCopyTypes(kernel, function);
    selectInputViews(function);
    analyzeControlFlow(kernel, function, region);
    active.erase(function.name);
}

void lowerRegion(const Library &library, Kernel &region) {
    std::set<string> active;
    lower(library, region, region.functions.front(), active);
    validateRegionWrites(region);
}

vector<Kernel> compile(const Library &library, const string &path, Diagnostics &diagnostics, uint32_t requestedHeader) {
    requireFusion(path.starts_with("/lib/"), "expected /lib/foo");
    string name = path.substr(5);
    auto start = name.rfind('/') + 1;
    string leaf = name.substr(start);
    bool direct = leaf.starts_with('_');
    if (direct) leaf.erase(0, 1);
    const bool numbered = !direct && !leaf.starts_with('0')
        && leaf.find_first_not_of("0123456789") == string::npos;
    requireFusion(!leaf.empty() && !name.starts_with('/') && name.find("//") == string::npos &&
                      name.find('.') == string::npos && (numbered || std::isalpha(uint8_t(leaf[0])) || uint8_t(leaf[0]) >= 128) &&
                      std::ranges::all_of(leaf, [](unsigned char c) { return c >= 128 || std::isalnum(c) || c == '_'; }),
                  "expected a rwfunc or rwkernel name");
    if (direct) {
        requireFusion(!requestedHeader, "loop entry requires a rwfunc");
        Kernel kernel;
        kernel.name = name;
        kernel.implementations.push_back(readImplementation(library, kernel, name));
        vector<Kernel> result;
        result.push_back(std::move(kernel));
        return result;
    }
    string symbol = name.substr(0, start) + "_" + leaf;
    string owner = "/lib/" + symbol;
    requireFusion(!primitive(symbol) && (!library.find(owner) || library.text(owner, "def rwkernel").substr(5) == name),
                  "/lib/" + name + " cannot publish " + owner + ": " + symbol + " already belongs to a rwkernel");
    auto root = library.function(name);
    if (requestedHeader && root.requiresArtifact)
        throw Unsupported(name + " requires a whole-function artifact", path + "/.target", "unsupported-architecture");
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
        if (root.requiresArtifact) throw;
        vector<Finding> missed;
        auto &checked = kernel.functions.front();
        auto regions = extractRegions(library, checked.retained.empty() ? foldMembers(library, root) : checked, missed, 0);
        if (regions.empty()) {
            failure.notes.insert(failure.notes.end(), missed.begin(), missed.end());
            throw;
        }
        library.verifyPositions(root);
        diagnostics.explain(failure, path, Explanation::PartialFusion);
        if (diagnostics.missed)
            for (auto &item : missed) diagnostics.report("remark", "-Rpass-missed=fusion", item.location, item.message);
        return regions;
    }
    auto &function = kernel.functions.front();
    if (!function.tail.empty() || function.frameWords) library.verifyPositions(root);
    function.leaf = planLeaf(function, diagnostics);
    if (function.leaf.branch && diagnostics.passed)
        diagnostics.report("remark", "-Rpass=fusion", instructionKey(function.name, function.leaf.branch),
                           "inline terminal branch at " + to_string(function.continuations.size()) +
                               " recursive call sites");
    if (function.frameWords && !function.leaf.branch && diagnostics.missed)
        diagnostics.report("remark", "-Rpass-missed=fusion", instructionKey(function.name, function.entry),
                           "retain recursive calls: no safe terminal branch within the inline budget and branching policy");
    vector<Kernel> result;
    result.push_back(std::move(kernel));
    return result;
}
}
