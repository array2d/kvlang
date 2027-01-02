#include "analysis.hpp"
#include <kvlangxvalue/kvlangxvalue.h>
#include <ranges>
#include <rwkernel_argument.h>

namespace v9 {
static void validateFlow(const Kernel &kernel, Function &function) {
    using Names = std::set<string>;
    std::map<uint32_t, Names> incoming;
    bool region = kernel.region() && &function == &kernel.functions.front();
    Names inputs = function.outputsNeedingInitialValues;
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
            if (step.target == "_return" && (function.optional.contains(name) || function.recovery.contains(name) ||
                                             function.conditionalWrites.contains(name)))
                continue;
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
        auto child = step.function ? std::ranges::find(kernel.functions, step.target, &Function::name) : kernel.functions.end();
        for (size_t i = 0; i < step.writes.size(); ++i) {
            const auto &name = step.writes[i].name;
            if (name == "_") continue;
            if (step.function) {
                const auto &slot = child->outputs[i].name;
                if (child->outputsNeedingInitialValues.contains(slot)) {
                    if (name.starts_with("*[0,") && !defined.contains(name))
                        throw Failure("output requires read and write access to " + name, "permission",
                                      instructionKey(function.name, row, int(i + 1)));
                    if (!defined.contains(name)) function.conditionalLocals.insert(name);
                }
                if (child->conditionalWrites.contains(slot)) {
                    requireFusion(!step.memberWrite, "conditional member write requires the original key");
                    if (name.starts_with("*[0,")) continue;
                    if (!defined.contains(name)) {
                        requireFusion(scalar(step.writes[i].type), "conditional result needs an existing destination");
                        function.conditionalLocals.insert(name);
                    }
                }
            }
            defined.insert(name);
        }
        for (auto next : step.successors) pending.emplace_back(next, defined);
    }
}

static bool writesOnlyAtReturn(const Kernel &kernel, const Function &function) {
    if (!function.outputsNeedingInitialValues.empty()) return false;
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
            if (transfer.target != "_goto" && (transfer.target != "_copy" || transfer.reads.front().isMember() ||
                                               function.conditionalLocals.contains(transfer.reads.front().name) ||
                                               function.optional.contains(transfer.reads.front().name) ||
                                               function.optional.contains(transfer.writes.front().name)))
                return false;
            next = transfer.successors.front();
        }
    }
    return true;
}

static void classifyRecursion(Function &function) {
    bool optionalOutput = std::ranges::any_of(
        function.outputs, [&](const Operand &output) { return function.optional.contains(output.name); });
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
            } else if (transfer.target != "_goto")
                break;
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
                    function.retained.push_back(
                        {instructionKey(function.name, row),
                         "retain frame: a temporary and an optional output can have different bindings"});
                else
                    function.retained.push_back(
                        {instructionKey(function.name, row),
                         "retain frame: forwarding temporary outputs may expose writes before a failed call returns"});
                continue;
            }
        }
        string reason =
            after.function ? "still calls a function " + after.target : "still computes " + after.target.substr(1);
        if (after.target == "_return") reason = "changes the recursive output order or values";
        function.retained.push_back({instructionKey(function.name, row),
                                     "non-tail recursion, retain frame: row " + to_string(next) + " " + reason});
    }
}

static const char *failureRisk(const Instruction &step) {
    if (std::ranges::any_of(step.reads, [](const auto &input) { return input.isMember(); }))
        return "element update cannot replay a nested structure field read";
    if (step.target == "string/_char" || step.target == "string/_ord" || step.target == "string/_slice" ||
        step.target == "ndarray/_at")
        return "element update cannot replay a nested indexed access";
    if ((step.target == "_div" || step.target == "_mod") && step.reads.front().type == "int64" &&
        (!step.reads[1].name.empty() || !step.reads[1].bits))
        return "nested call requires a nonzero constant divisor";
    if (step.target == "_int64" && step.reads.front().type.starts_with("float"))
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

LeafReturn planLeaf(const Function &function, const Diagnostics &diagnostics) {
    if (!function.frameWords || !function.optional.empty() || !function.unprovenWrites.empty()) return {};
    unsigned budget = diagnostics.recursiveBudget.value_or(8) / function.continuations.size();
    if (!budget) return {};
    auto straight = [&](uint32_t row, vector<uint32_t> &path) {
        std::set<uint32_t> seen;
        while (seen.insert(row).second && path.size() < budget) {
            auto &step = function.rows.at(row);
            if (std::ranges::any_of(step.reads, [](const auto &input) { return input.isMember(); })) break;
            if (step.target == "_return" || step.target == "_branch") return row;
            if (!primitive(step.target) || step.target == "_div" || step.target == "_mod" || step.target == "_isnullptr" ||
                !step.implementation.empty())
                break;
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
                return step.target == "_sub" && step.reads[0].name == input.name && step.reads[1].name.empty() &&
                       int64_t(step.reads[1].bits) > 0;
            }))
            return index + 1;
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
            if (!step.changesLangtype())
                for (auto &output : step.writes) required.erase(output.name);
            if (step.function) {
                auto child = std::ranges::find(kernel.functions, step.target, &Function::name);
                for (size_t i = 0; i < step.writes.size(); ++i)
                    if (child->outputsNeedingInitialValues.contains(child->outputs[i].name)) required.insert(step.writes[i].name);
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

void analyzeControlFlow(const Kernel &kernel, Function &function, bool region) {
    requireFusion(!function.outputs.empty(), function.name + " has no output slots for a whole-function kernel");
    validateFlow(kernel, function);
    function.writesAtReturn = writesOnlyAtReturn(kernel, function);
    classifyRecursion(function);
    if (!function.retained.empty())
        requireFusion(std::ranges::none_of(function.rows,
                                           [](const auto &row) {
                                               return std::ranges::any_of(row.second.writes, [](const auto &write) {
                                                   return write.type == "[]char/utf32";
                                               });
                                           }),
                      "a borrowed string slice cannot cross a suspended recursive call");
    bool localShape =
        std::ranges::any_of(function.rows, [](const auto &row) { return row.second.target == "ndarray/_shape"; });
    bool traceRecursion = !kernel.region() && (!function.tail.empty() || !function.retained.empty()) &&
                          (!kernel.functions.front().outputsNeedingInitialValues.empty() || std::ranges::any_of(kernel.functions, mayFail));
    function.traceTail = !function.tail.empty() && traceRecursion;
    if (region || (!kernel.region() && (function.retained.empty() || traceRecursion || localShape))) {
        for (const auto &[row, step] : function.rows) {
            for (size_t column = 0; column < step.writes.size(); ++column) {
                const auto &output = step.writes[column];
                const auto &name = output.name;
                if (name == "_" || name.starts_with("*")) continue;
                if (region && std::ranges::find(function.outputs, name, &Operand::name) != function.outputs.end()) continue;
                uint8_t kind = step.target == "kvlang/_resolvekey" ? uint8_t(RWKERNEL_INTEGER_MAP)
                               : step.target == "ndarray/_shape"   ? uint8_t(RWKERNEL_READ_ARRAY)
                               : output.type == "[]char/utf32"     ? uint8_t(RWKERNEL_UTF32_VIEW)
                                                                   : scalar(output.type);
                uint64_t coordinate = uint64_t(row) << 32 | (column + 1) << 8 | kind;
                if (auto local = function.localTypeCoordinates.find(name); local != function.localTypeCoordinates.end())
                    local->second.try_emplace(kind, coordinate);
                if (function.frameLocals.try_emplace(name, coordinate).second)
                    function.localWords += kind == RWKERNEL_READ_ARRAY   ? 2 + KVLANG_XVALUE_COMPACT_MAX_AXES
                                           : kind == RWKERNEL_UTF32_VIEW ? 4
                                                                         : 2;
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
}

void validateRegionWrites(const Kernel &region) {
    if (!region.functions.front().writesElements) return;
    for (auto &function : region.functions) {
        requireFusion(function.conditionalLocals.empty() && (function.writesElements || function.optional.empty()) &&
                          function.tail.empty(),
                      "element update cannot replay a call with conditional bindings or recursion");
        if (function.writesElements) continue;
        for (auto &[row, step] : function.rows)
            if (const auto *reason = failureRisk(step)) throw Unsupported(reason);
    }
}
}
