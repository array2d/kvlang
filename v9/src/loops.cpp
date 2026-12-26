#include "compiler.hpp"
#include <optional>
#include <rwkernel_argument.h>
#include <llvm/ADT/PostOrderIterator.h>
#include <llvm/Analysis/CFG.h>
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
        if (step.target == function.name || step.target == "_return") return false;
        if (!primitive(step.target) && !step.function && !utf32Access(step.target) && step.target != "compactarray/_at" &&
            step.target != "compactarray/_set" && step.implementation != integerMemberLookup &&
            step.implementation != integerMemberStore &&
            library.implementationTarget(step.target) != "compute")
            return false;
        auto local = [](const Operand &operand) {
            return operand.name != "_" && std::ranges::all_of(operand.name, [](unsigned char c) {
                       return c >= 128 || std::isalnum(c) || c == '_';
                   });
        };
        for (size_t index = 0; index < step.reads.size(); ++index) {
            const auto &value = step.reads[index];
            if (index == 0 && utf32Access(step.target)) {
                if (value.name.empty() || (!local(value) && !value.name.starts_with("*[0,-"))) return false;
            } else if ((step.function || (step.implementation == integerMemberLookup && !index)) &&
                rwkernel_map_binding(loopInput(value.type))) {
                if (value.name.empty() || (!local(value) && !value.name.starts_with("*[0,-"))) return false;
            } else if (index == 0 && step.target == "compactarray/_at") {
                if (!loopInput(value.type) || !local(value) || value.name.empty()) return false;
            } else if (!scalar(value.type) || (!local(value) && !value.name.starts_with("*[0,-"))) {
                return false;
            }
        }
        if (step.implementation == integerMemberStore || step.target == "string/_char")
            return step.writes.size() == 1 && local(step.writes.front()) && !step.writes.front().name.empty();
        if (step.target == "compactarray/_set")
            return step.writes.size() == 1 && step.reads.size() == 2 && local(step.writes.front()) &&
                   !step.writes.front().name.empty() && step.writes.front().type.ends_with("]int64");
        return std::ranges::all_of(step.writes,
                                   [&](const auto &value) { return scalar(value.type) && local(value); });
    }

    bool needed(Block *start, const string &name) const {
        vector<Block *> pending{start};
        Blocks visited;
        while (!pending.empty()) {
            auto block = pending.back();
            pending.pop_back();
            if (!visited.insert(block).second) continue;
            const auto &step = instruction(block);
            const auto &reads = step.target == "_return" ? function.outputs : step.reads;
            if (std::ranges::find(reads, name, &Operand::name) != reads.end()) return true;
            auto output = std::ranges::find(step.writes, name, &Operand::name);
            if (output != step.writes.end()) {
                if (step.function) {
                    auto column = output - step.writes.begin() + 1;
                    auto key = "/lib/" + step.target + "/.param/[0," + to_string(column) + "]";
                    if (library.find(key) && (library.text(key, "def langtype").at(0) & 2)) return true;
                }
                continue;
            }
            for (auto next : llvm::successors(block)) pending.push_back(next);
        }
        return false;
    }

    bool initialized(Block *entry, const string &name) const {
        if (name.starts_with("*[0,-")) return true;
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
                instruction(block).target == "compactarray/_set" ||
                instruction(block).implementation == integerMemberStore || !loopInstruction(instruction(block)))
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

    std::optional<Finding> writeBarrier(llvm::Loop &loop, Block *entry, const Blocks &body,
                                        InplaceRange &range) const {
        auto write = std::ranges::find_if(
            body, [&](Block *block) { return instruction(block).target == "compactarray/_set"; });
        if (write == body.end()) return std::nullopt;
        auto barrier = [&](Block *block, const string &reason) {
            return Finding{instructionKey(function.name, numbers.at(block)),
                           instruction(block).target + " " + reason};
        };
        auto header = loop.getHeader();
        auto latch = loop.getLoopLatch();
        auto test = header->getSingleSuccessor();
        if (!loop.isInnermost() || !latch || !test || loop.getExitingBlock() != test ||
            instruction(latch).target != "_goto")
            return barrier(header, "requires an innermost single-exit loop for in-place writes");
        llvm::ReversePostOrderTraversal<llvm::Function *> order(header->getParent());
        if (llvm::containsIrreducibleCFG<Block *>(order, loops))
            return barrier(header, "has irreducible control flow");
        const auto &comparison = instruction(header);
        const auto &branch = instruction(test);
        if (comparison.target != "_lt" || comparison.reads.size() != 2 || comparison.writes.size() != 1 ||
            branch.target != "_branch" || branch.reads.size() != 3 ||
            branch.reads[0].name != comparison.writes[0].name ||
            !loop.contains(test->getTerminator()->getSuccessor(0)))
            return barrier(header, "requires a strict upper bound for in-place writes");
        const auto &array = instruction(*write).writes.front();
        if (!std::ranges::any_of(function.rows, [&](const auto &item) {
                const auto &[row, step] = item;
                return step.target == "compactarray/_fill" && step.writes.size() == 1 &&
                       step.writes[0].name == array.name && step.writes[0].type == array.type &&
                       dominance.properlyDominates(blocks.at(row), entry);
            }))
            return barrier(*write, "requires local allocation of " + array.name + " on every incoming path");

        std::map<string, vector<Block *>> initializers, updates;
        for (auto block : body) {
            auto &step = instruction(block);
            if (step.function || step.target == "kvlang/_resolvekey" || step.target == "string/_char" ||
                step.target == "_div" || step.target == "_mod")
                return barrier(block, "can fail after an in-place write");
            if (step.target == "compactarray/_set") {
                if (!loop.contains(block) || step.writes[0].name != array.name ||
                    step.writes[0].type != array.type)
                    return barrier(block, "requires all writes to target one local array inside the loop");
                continue;
            }
            for (auto &output : step.writes) {
                if (output.name == array.name) return barrier(block, "rebinds " + array.name);
                (loop.contains(block) ? updates : initializers)[output.name].push_back(block);
            }
        }
        auto constantOne = [](const Operand &value) {
            return value.name.empty() && value.type == "int64" && value.bits == 1;
        };
        auto increment = [&](const string &name) -> Block * {
            if (updates[name].size() != 1) return nullptr;
            auto block = updates[name].front();
            auto &assignment = instruction(block);
            auto previous = block->getSinglePredecessor();
            if (assignment.target != "_copy" || !previous || !loop.contains(previous)) return nullptr;
            auto &step = instruction(previous);
            return step.target == "_add" && step.reads.size() == 2 && step.reads[0].name == name &&
                           constantOne(step.reads[1]) && step.writes[0].name == assignment.reads[0].name
                       ? block
                       : nullptr;
        };
        auto cursor = comparison.reads[0].name;
        auto advance = increment(cursor);
        if (!advance || latch->getSinglePredecessor() != advance || advance->getSingleSuccessor() != latch ||
            initializers[cursor].size() != 1)
            return barrier(header, "requires one initialization and one unit increment of " + cursor +
                                       " per back edge");
        auto &start = instruction(initializers[cursor].front());
        if (start.target != "_copy" || start.reads.size() != 1)
            return barrier(initializers[cursor].front(),
                           "must initialize " + cursor + " from the lower bound");
        range.array = array.name;
        range.begin = start.reads.front().name;
        range.end = comparison.reads[1].name;
        for (const auto &bound : {range.begin, range.end})
            if (bound.empty() || !initializers[bound].empty() || !updates[bound].empty())
                return barrier(header, "requires loop-invariant lower and upper slots");

        for (auto block : body) {
            auto &step = instruction(block);
            bool read = step.target == "compactarray/_at";
            if (!read && step.target != "compactarray/_set") continue;
            if (read && (step.reads.size() != 2 || step.reads[0].name != array.name ||
                         step.reads[0].type != array.type))
                return barrier(block, "reads outside the single in-place array " + array.name);
            const auto &index = step.reads[read ? 1 : 0].name;
            if (index == range.end || index == range.begin) continue;
            if (!loop.contains(block)) return barrier(block, "uses an index outside the bounded loop");
            if (index == cursor) continue;
            auto update = increment(index);
            if (!update || !dominance.dominates(update, block) || initializers[index].size() != 1)
                return barrier(block, "cannot prove bounds for index " + index +
                                          ". Each access needs a dominating unit increment");
            auto &before = instruction(initializers[index].front());
            if (before.target != "_sub" || before.reads.size() != 2 || before.reads[0].name != range.begin ||
                !constantOne(before.reads[1]))
                return barrier(initializers[index].front(),
                               "must initialize " + index + " to the lower bound minus one");
        }
        return std::nullopt;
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

    vector<Kernel> extract(const string &symbol, vector<Finding> &missed, uint32_t requestedHeader) {
        vector<Kernel> kernels;
        Blocks covered;
        auto appendRegion = [&](Block *entry, Block *exit, const Blocks &body, InplaceRange range) {
            Function region;
            region.name = function.name;
            region.ctime = function.ctime;
            region.entry = numbers.at(entry);
            for (auto block : body) region.rows.emplace(numbers.at(block), instruction(block));
            region.range = std::move(range);
            std::map<string, Coordinate> uses, definitions;
            for (auto &[row, step] : region.rows) {
                if (step.implementation == integerMemberStore) {
                    const auto &map = step.writes.front();
                    if (!std::ranges::any_of(function.rows, [&](const auto &item) {
                        auto &[initial, allocation] = item;
                        return allocation.target == "map/_new" && allocation.writes.size() == 1 &&
                               allocation.writes[0].name == map.name && allocation.writes[0].type == map.type &&
                               dominance.properlyDominates(blocks.at(initial), entry);
                    })) {
                        missed.push_back({instructionKey(function.name, row), "map update needs a dominating local map/_new"});
                        return;
                    }
                    region.writesMembers = true;
                    region.inplace.insert(map.name);
                }
                for (size_t i = 0; i < step.reads.size(); ++i)
                    if (!step.reads[i].name.empty()) uses.try_emplace(step.reads[i].name, row, -int(i + 1));
                for (size_t i = 0; i < step.writes.size(); ++i) {
                    definitions.try_emplace(step.writes[i].name, row, int(i + 1));
                    uses.try_emplace(step.writes[i].name, row, int(i + 1));
                }
            }
            Kernel kernel;
            kernel.name = symbol + ".region." + to_string(region.entry);
            kernel.exit = numbers.at(exit);
            auto bind = [&](const Coordinate &position) {
                auto [row, column] = position;
                auto &step = region.rows.at(row);
                return column < 0 ? step.reads.at(-column - 1) : step.writes.at(column - 1);
            };
            for (auto &[name, position] : uses) {
                if (name == region.range.array || region.inplace.contains(name) || !needed(entry, name)) continue;
                if (!initialized(entry, name)) {
                    missed.push_back({instructionKey(function.name, position.first),
                                      "no dominating initialization for " + name});
                    return;
                }
                if (definitions.contains(name) && (region.writesMembers || needed(exit, name)))
                    region.inplace.insert(name);
                else
                    region.inputs.push_back(bind(position));
            }
            for (auto &[name, position] : definitions) {
                if (name != region.range.array && !region.inplace.contains(name) && !needed(exit, name)) {
                    if (!region.writesMembers || region.rows.at(position.first).implementation == integerMemberLookup)
                        continue;
                    region.recovery.insert(name);
                }
                region.outputs.push_back(bind(position));
            }
            if (!region.recovery.empty())
                std::ranges::stable_partition(region.outputs, [&](const Operand &output) {
                    return !region.recovery.contains(output.name);
                });
            if (!region.outputCount()) {
                missed.push_back({instructionKey(function.name, region.entry), "no output used after region"});
                return;
            }
            region.rows[kernel.exit].target = "_return";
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
            if (covered.contains(header) || (requestedHeader && requestedHeader != numbers.at(header))) continue;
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
            if (!exit || loop->contains(exit)) {
                reject(header, "has no common exit outside the loop");
                continue;
            }
            Blocks body;
            vector<Block *> pending{header};
            bool pure = true;
            while (!pending.empty()) {
                Block *block = pending.back();
                pending.pop_back();
                if (block == exit || !body.insert(block).second) continue;
                auto &step = instruction(block);
                if (!dominance.dominates(header, block) || !loopInstruction(step)) {
                    reject(block, !dominance.dominates(header, block)
                                      ? "can also be reached outside this loop"
                                  : step.function ? "requires a recursive frame or non-scalar bindings"
                                  : !primitive(step.target) && !step.target.starts_with("compactarray/")
                                      ? "requires runtime dispatch in extracted loops"
                                      : "uses an unsupported operand type or nonlocal slot");
                    pure = false;
                    break;
                }
                for (auto next : llvm::successors(block)) pending.push_back(next);
            }
            if (!pure) continue;
            auto entry = requestedHeader ? header : includeInitializers(*loop, body);
            InplaceRange range;
            if (auto barrier = writeBarrier(*loop, entry, body, range)) {
                barrier->message =
                    "loop at row " + to_string(numbers.at(header)) + " not fused: " + barrier->message;
                missed.push_back(std::move(*barrier));
                continue;
            }
            appendRegion(entry, exit, body, std::move(range));
        }
        if (requestedHeader) return kernels;
        if (!function.retained.empty() || !function.loopCandidate) {
            bool recursive = !function.retained.empty();
            std::set<uint32_t> entries{function.entry};
            auto boundary = [&](const Instruction &step) {
                return step.target == "_branch" || step.target == "_goto" || step.target == function.name ||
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
                    if (boundary(step) || step.successors.size() != 1 || step.target == "compactarray/_set")
                        break;
                    body.insert(exit);
                    exit = exit->getSingleSuccessor();
                    if (entries.contains(numbers.at(exit))) break;
                }
                if (body.size() >= (recursive ? 1u : 2u)) appendRegion(entry, exit, body, {});
            }
        }
        return kernels;
    }
};

vector<Kernel> extractRegions(const Library &library, const Function &function, const string &symbol, vector<Finding> &missed, uint32_t requestedHeader) {
    return Flow(library, function).extract(symbol, missed, requestedHeader);
}
}
