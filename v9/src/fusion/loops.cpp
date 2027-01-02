#include "compiler.hpp"
#include <rwkernel_argument.h>
#include <llvm/Analysis/LoopInfo.h>
#include <llvm/Analysis/PostDominators.h>
#include <llvm/IR/Dominators.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/Module.h>

namespace v9 {
using Block = llvm::BasicBlock;
using Blocks = std::set<Block *>;

class Flow {
    llvm::LLVMContext context;
    llvm::Module module{"control", context};
    std::map<Block *, uint32_t> numbers;
    std::map<uint32_t, Block *> blocks;
    const Library &library;
    const Function &function;
    llvm::DominatorTree dominance;
    llvm::PostDominatorTree postDominance;
    llvm::LoopInfo loops;

    const Instruction &instruction(Block *block) const { return function.rows.at(numbers.at(block)); }

    bool loopInstruction(const Instruction &step) const {
        if (step.variadic || step.target == function.name || step.target == "_return") return false;
        if (!primitive(step.target) && !step.function && !step.utf32Access() && !numericConversion(step.target) &&
            !arrayRead(step.target) && step.target != "ndarray/_set" && step.target != "xvalue/_bodylen" &&
            step.implementation != integerMemberLookup &&
            step.implementation != integerMemberAddress &&
            library.implementationTarget(step.target) != "compute")
            return false;
        auto local = [](const Operand &operand) {
            std::string_view name = operand.name;
            if (rwkernel_group_binding(loopInput(operand.type))) {
                if (!name.ends_with('/')) return false;
                name.remove_suffix(1);
            }
            return name != "_" && std::ranges::all_of(name, [](unsigned char c) {
                       return c >= 128 || std::isalnum(c) || c == '_';
                   });
        };
        for (size_t index = 0; index < step.reads.size(); ++index) {
            const auto &value = step.reads[index];
            const auto &slot = function.bindingSlot(value);
            bool input = local(slot) || std::ranges::find(function.inputs, slot.name, &Operand::name) != function.inputs.end() ||
                         (function.outputsNeedingInitialValues.contains(slot.name) && rwkernel_group_binding(loopInput(slot.type))) ||
                         (!index && step.implementation == integerMemberAddress && function.outputGroup(slot.name));
            if (step.target == "_isnullptr") {
                if (index || !value.name.starts_with("[0,")) return false;
            } else if (utf32Pair(step.target) || (!index && step.utf32Access()) ||
                       ((step.function || step.target == "xvalue/_bodylen") && readView(value.type)) ||
                       (!index && (step.implementation == integerMemberLookup || step.implementation == integerMemberAddress) &&
                        rwkernel_map_binding(loopInput(value.type)))) {
                if (!input || (value.name.empty() && !utf32Literal(value))) return false;
            } else if (!index && arrayRead(step.target)) {
                if (loopInput(value.type) != RWKERNEL_READ_ARRAY || value.name.empty() ||
                    (!input && !function.outputsNeedingInitialValues.contains(value.name))) return false;
            } else if (!scalar(value.type) || (!input && !function.outputsNeedingInitialValues.contains(value.name))) {
                return false;
            }
        }
        if (step.memberWrite) {
            const auto &group = function.bindingSlot(step.writes.front());
            return local(group) || function.outputGroup(group.name);
        }
        if (step.target == "string/_char" || step.target == "string/_slice" || step.target == "ndarray/_shape")
            return step.writes.size() == 1 && local(step.writes.front()) && !step.writes.front().name.empty();
        if (step.target == "ndarray/_set") {
            if (step.writes.size() != 1 || step.reads.size() < 2) return false;
            const auto &array = step.writes.front();
            const auto &root = function.bindingSlot(array);
            return loopInput(array.type) == RWKERNEL_READ_ARRAY && !array.name.empty() &&
                   (local(array) || (loopInput(root.type) == RWKERNEL_STRUCTURE_VIEW && function.outputsNeedingInitialValues.contains(root.name)) ||
                    std::ranges::any_of(function.outputs, [&](const Operand &parameter) {
                        return array.name == parameter.name && array.type == parameter.type;
                    }));
        }
        return std::ranges::all_of(step.writes, [&](const auto &value) {
            return scalar(value.type) && (local(value) ||
                   std::ranges::find(function.outputs, value.name, &Operand::name) != function.outputs.end());
        });
    }

    bool needed(Block *start, const string &name, const Blocks *body = nullptr) const {
        vector<Block *> pending{start};
        Blocks visited;
        while (!pending.empty()) {
            auto block = pending.back();
            pending.pop_back();
            if ((body && !body->contains(block)) || !visited.insert(block).second) continue;
            const auto &step = instruction(block);
            if (step.memberWrite) {
                auto pointer = std::get_if<string>(&step.memberWrite->key);
                if (pointer && *pointer == name) return true;
            }
            const auto &reads = step.target == "_return" ? function.outputs : step.reads;
            if (std::ranges::any_of(reads, [&](const Operand &value) { return function.bindingSlot(value).name == name; })) return true;
            auto output = std::ranges::find(step.writes, name, &Operand::name);
            if (output != step.writes.end()) {
                if (step.function) {
                    auto column = output - step.writes.begin() + 1;
                    if (library.requiresInitialOutput("/lib/" + step.target, column)) return true;
                }
                continue;
            }
            for (auto next : llvm::successors(block)) pending.push_back(next);
        }
        return false;
    }

    bool initialized(Block *entry, const string &name) const {
        if (name.starts_with("*[0,-") || name.starts_with("[0,") || function.outputsNeedingInitialValues.contains(name)) return true;
        for (auto &[row, step] : function.rows)
            if (std::ranges::find(step.writes, name, &Operand::name) != step.writes.end() &&
                dominance.properlyDominates(blocks.at(row), entry))
                return true;
        return false;
    }

    Block *includeInitializers(llvm::Loop &loop, Blocks &body) const {
        Block *entry = loop.getHeader();
        Blocks prefix;
        for (auto block = loop.getLoopPreheader(); block; block = block->getSinglePredecessor()) {
            auto previous = block->getSinglePredecessor();
            if (!previous || previous->isEntryBlock() || !block->getSingleSuccessor() ||
                instruction(block).target == "ndarray/_set" ||
                instruction(block).memberWrite || !loopInstruction(instruction(block)))
                break;
            prefix.insert(block);
            auto &transfer = instruction(previous).target;
            if (transfer == "_branch" || transfer == "_goto") {
                entry = block;
                body.insert(prefix.begin(), prefix.end());
            }
        }
        return entry;
    }

  public:
    Flow(const Library &store, const Function &source) : library(store), function(source) {
        auto signature = llvm::FunctionType::get(llvm::Type::getVoidTy(context), false);
        auto graph = llvm::Function::Create(signature, llvm::GlobalValue::InternalLinkage, "flow", module);
        auto start = llvm::BasicBlock::Create(context, "entry", graph);
        for (auto &[row, step] : function.rows) {
            auto block = llvm::BasicBlock::Create(context, "", graph);
            blocks.emplace(row, block);
            numbers.emplace(block, row);
        }
        llvm::IRBuilder<>(start).CreateBr(blocks.at(function.entry));
        for (auto &[row, step] : function.rows) {
            llvm::IRBuilder<> builder(blocks.at(row));
            auto &next = step.successors;
            if (next.empty())
                builder.CreateRetVoid();
            else if (next.size() == 1)
                builder.CreateBr(blocks.at(next[0]));
            else
                builder.CreateCondBr(llvm::UndefValue::get(builder.getInt1Ty()), blocks.at(next[0]),
                                     blocks.at(next[1]));
        }
        dominance.recalculate(*graph);
        postDominance.recalculate(*graph);
        loops.analyze(dominance);
    }

    vector<Kernel> extract(vector<Finding> &missed, uint32_t requestedHeader) {
        vector<Kernel> kernels;
        Blocks covered;
        auto appendRegion = [&](Block *entry, const Blocks &body) {
            Function region;
            region.name = function.name;
            region.ctime = function.ctime;
            region.entry = numbers.at(entry);
            Kernel kernel;
            for (auto block : body) {
                region.rows.emplace(numbers.at(block), instruction(block));
                for (auto next : llvm::successors(block))
                    if (!body.contains(next)) kernel.exits.insert(numbers.at(next));
            }
            auto liveAfter = [&](const string &name) {
                return std::ranges::any_of(kernel.exits, [&](auto row) { return needed(blocks.at(row), name); });
            };
            std::map<string, Coordinate> uses, definitions;
            for (auto &[row, step] : region.rows) {
                if (step.target == "_isnullptr") step.reads.front().type = "bool";
                if (step.memberWrite) {
                    auto pointer = std::get_if<string>(&step.memberWrite->key);
                    if (pointer && !definitions.contains(*pointer)) {
                        missed.push_back({instructionKey(function.name, row), "member path crosses the region entry"});
                        return;
                    }
                    if (pointer) step.writes.front() = function.bindingSlot(step.writes.front());
                }
                if (step.memberWrite || step.target == "ndarray/_set") {
                    const auto &container = function.bindingSlot(step.writes.front());
                    string allocator = step.target == "ndarray/_set" ? "ndarray/_fill" :
                                       loopInput(container.type) == RWKERNEL_STRUCTURE_VIEW ? "struct/_new" : "map/_new";
                    bool parameter = container.name.starts_with("*[0,");
                    if (!parameter && !std::ranges::any_of(function.rows, [&](const auto &item) {
                        auto &[initial, allocation] = item;
                        return allocation.target == allocator && allocation.writes.size() == 1 &&
                               allocation.writes[0] == container &&
                               dominance.properlyDominates(blocks.at(initial), entry);
                    })) {
                        missed.push_back({instructionKey(function.name, row), "element update needs a dominating local " + allocator});
                        return;
                    }
                    region.writesElements = true;
                    if (!parameter || function.outputsNeedingInitialValues.contains(container.name)) region.outputsNeedingInitialValues.insert(container.name);
                }
                for (size_t i = 0; i < step.reads.size(); ++i)
                    if (!step.reads[i].name.empty()) uses.try_emplace(function.bindingSlot(step.reads[i]).name, row, -int(i + 1));
                for (size_t i = 0; i < step.writes.size(); ++i) {
                    const auto &name = function.bindingSlot(step.writes[i]).name;
                    definitions.try_emplace(name, row, int(i + 1));
                    uses.try_emplace(name, row, int(i + 1));
                }
            }
            kernel.name = function.name + "/.region/" + to_string(region.entry);
            auto bind = [&](const Coordinate &position) {
                auto [row, column] = position;
                auto &step = region.rows.at(row);
                return function.bindingSlot(column < 0 ? step.reads.at(-column - 1) : step.writes.at(column - 1));
            };
            for (auto &[name, position] : uses) {
                if (region.outputsNeedingInitialValues.contains(name) || (name.starts_with('*') && definitions.contains(name)) ||
                    (name.starts_with("[0,") && uses.contains("*" + name)) || !needed(entry, name, &body)) continue;
                if (!initialized(entry, name)) {
                    missed.push_back({instructionKey(function.name, position.first),
                                      "no dominating initialization for " + name});
                    return;
                }
                if (definitions.contains(name) && (region.writesElements || liveAfter(name)))
                    region.outputsNeedingInitialValues.insert(name);
                else {
                    region.inputs.push_back(bind(position));
                    if (function.optional.contains(name)) region.optional.insert(name);
                }
            }
            vector<Operand> recovery;
            for (auto &[name, position] : definitions) {
                const auto &operation = region.rows.at(position.first).target;
                if (operation == "ndarray/_shape" || operation == "string/_slice") {
                    if (region.outputsNeedingInitialValues.contains(name)) {
                        missed.push_back({instructionKey(function.name, position.first), operation + " needs a separate local result"});
                        return;
                    }
                    continue;
                }
                if (operation == "kvlang/_resolvekey") {
                    if (liveAfter(name)) {
                        missed.push_back({instructionKey(function.name, position.first), "member path crosses the region exit"});
                        return;
                    }
                    continue;
                }
                if (!name.starts_with('*') && !region.outputsNeedingInitialValues.contains(name) && !liveAfter(name)) {
                    region.recovery.insert(name);
                    recovery.push_back(bind(position));
                    continue;
                }
                if (function.outputsNeedingInitialValues.contains(name)) region.outputsNeedingInitialValues.insert(name);
                if (function.optional.contains(name)) region.optional.insert(name);
                region.outputs.push_back(bind(position));
            }
            region.outputs.insert(region.outputs.end(), recovery.begin(), recovery.end());
            if (!region.outputCount()) {
                missed.push_back({instructionKey(function.name, region.entry), "no output used after region"});
                return;
            }
            for (auto row : kernel.exits) region.rows[row].target = "_return";
            kernel.functions.push_back(std::move(region));
            try {
                lowerRegion(library, kernel);
            } catch (const Unsupported &reason) {
                auto location = reason.location.empty() ? instructionKey(function.name, numbers.at(entry)) : reason.location;
                missed.push_back({location, kernel.name + ": " + reason.what()});
                return;
            }
            kernels.push_back(std::move(kernel));
            covered.insert(body.begin(), body.end());
        };
        for (auto loop : loops.getLoopsInPreorder()) {
            auto header = loop->getHeader();
            if (requestedHeader && requestedHeader != numbers.at(header)) continue;
            if (std::ranges::all_of(loop->blocks(), [&](Block *block) { return covered.contains(block); })) continue;
            auto reject = [&](Block *block, const string &reason) {
                missed.push_back({instructionKey(function.name, numbers.at(block)),
                                  "loop at row " + to_string(numbers.at(header)) +
                                      " not fused: " + instruction(block).target + " " + reason});
            };
            llvm::SmallVector<Block *, 4> exits;
            loop->getExitBlocks(exits);
            Block *exit = nullptr;
            for (auto block : exits) {
                exit = exit ? postDominance.findNearestCommonDominator(exit, block) : block;
                if (!exit) break;
            }
            Blocks body;
            vector<Block *> pending{header};
            Block *boundary = nullptr;
            while (!pending.empty()) {
                Block *block = pending.back();
                pending.pop_back();
                if (block == exit || (!exit && !loop->contains(block)) || body.contains(block)) continue;
                if (!dominance.dominates(header, block) || !loopInstruction(instruction(block))) {
                    boundary = block;
                    continue;
                }
                body.insert(block);
                for (auto next : llvm::successors(block)) pending.push_back(next);
            }
            if (std::ranges::none_of(llvm::predecessors(header), [&](Block *block) { return body.contains(block); })) {
                auto blocked = boundary ? boundary : header;
                const auto &step = instruction(blocked);
                reject(blocked, !dominance.dominates(header, blocked)
                                  ? "can also be reached outside this loop"
                              : step.variadic ? "requires runtime dispatch for variadic reads"
                              : step.function ? "requires a recursive frame or non-scalar bindings"
                              : !primitive(step.target) && !step.target.starts_with("ndarray/")
                                  ? "requires runtime dispatch in extracted loops"
                                  : "uses an unsupported operand type or nonlocal slot");
                continue;
            }
            if (exits.empty() && !boundary) {
                reject(header, "has no exit outside the loop");
                continue;
            }
            auto entry = requestedHeader || boundary || covered.contains(header) ? header : includeInitializers(*loop, body);
            appendRegion(entry, body);
        }
        if (requestedHeader) return kernels;
        if (!function.retained.empty() || !function.loopCandidate) {
            bool recursive = !function.retained.empty();
            std::set<uint32_t> entries{function.entry};
            auto boundary = [&](const Instruction &step) {
                return step.variadic || step.target == "_branch" || step.target == "_goto" || step.target == function.name ||
                       (!recursive && !loopInstruction(step));
            };
            for (auto &[row, step] : function.rows)
                if (boundary(step)) entries.insert(step.successors.begin(), step.successors.end());
            for (auto row : entries) {
                auto entry = blocks.at(row);
                auto exit = entry;
                Blocks body;
                while (!covered.contains(exit)) {
                    auto &step = instruction(exit);
                    if (boundary(step) || step.successors.size() != 1 || step.target == "ndarray/_set")
                        break;
                    body.insert(exit);
                    exit = exit->getSingleSuccessor();
                    if (entries.contains(numbers.at(exit))) break;
                }
                if (body.size() >= (recursive ? 1u : 2u)) appendRegion(entry, body);
            }
        }
        return kernels;
    }
};

vector<Kernel> extractRegions(const Library &library, const Function &function, vector<Finding> &missed, uint32_t requestedHeader) {
    if (!function.localTypeCoordinates.empty()) {
        missed.push_back({instructionKey(function.name, function.entry), "local langtype changes require whole-function fusion"});
        return {};
    }
    return Flow(library, function).extract(missed, requestedHeader);
}
}
