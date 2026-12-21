#include "compiler.hpp"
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
    const Function &function;
    llvm::DominatorTree dominance;
    llvm::PostDominatorTree postDominance;
    llvm::LoopInfo loops;

    const Instruction &instruction(Block *block) const { return function.rows.at(numbers.at(block)); }

    static bool loopInstruction(const Instruction &step) {
        if (step.function || step.variadic || (!primitive(step.target) && step.target != "compactarray/_at") ||
            step.target == "_return")
            return false;
        auto local = [](const Operand &operand) {
            return operand.name != "_" && std::ranges::all_of(operand.name, [](unsigned char c) {
                       return c >= 128 || std::isalnum(c) || c == '_';
                   });
        };
        for (size_t index = 0; index < step.reads.size(); ++index) {
            const auto &value = step.reads[index];
            if (index == 0 && step.target == "compactarray/_at") {
                if (!loopInput(value.type) || !local(value) || value.name.empty()) return false;
            } else if (!scalar(value.type) || (!local(value) && !value.name.starts_with("*[0,-"))) {
                return false;
            }
        }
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
            if (std::ranges::find(step.reads, name, &Operand::name) != step.reads.end()) return true;
            if (std::ranges::find(step.writes, name, &Operand::name) != step.writes.end()) continue;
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
                !loopInstruction(instruction(block)))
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
    explicit Flow(const Function &source) : function(source) {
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

    vector<Kernel> extract(const string &symbol) {
        vector<Kernel> kernels;
        Blocks covered;
        for (auto loop : loops.getLoopsInPreorder()) {
            auto header = loop->getHeader();
            if (covered.contains(header)) continue;
            llvm::SmallVector<Block *, 4> exits;
            loop->getExitBlocks(exits);
            Block *exit = nullptr;
            for (auto block : exits) {
                exit = exit ? postDominance.findNearestCommonDominator(exit, block) : block;
                if (!exit) break;
            }
            if (!exit || loop->contains(exit)) continue;
            Blocks body;
            vector<Block *> pending{header};
            bool pure = true;
            while (!pending.empty()) {
                Block *block = pending.back();
                pending.pop_back();
                if (block == exit || !body.insert(block).second) continue;
                if (!dominance.dominates(header, block) || !loopInstruction(instruction(block))) {
                    pure = false;
                    break;
                }
                for (auto next : llvm::successors(block)) pending.push_back(next);
            }
            if (!pure) continue;
            auto entry = includeInitializers(*loop, body);
            Function region;
            region.name = function.name;
            region.ctime = function.ctime;
            region.entry = numbers.at(entry);
            for (auto block : body) region.rows.emplace(numbers.at(block), instruction(block));
            std::map<string, Coordinate> uses, definitions;
            for (auto &[row, step] : region.rows) {
                for (size_t i = 0; i < step.reads.size(); ++i)
                    if (!step.reads[i].name.empty()) uses.try_emplace(step.reads[i].name, row, -int(i + 1));
                for (size_t i = 0; i < step.writes.size(); ++i) {
                    definitions.try_emplace(step.writes[i].name, row, int(i + 1));
                    uses.try_emplace(step.writes[i].name, row, int(i + 1));
                }
            }
            Kernel kernel;
            kernel.name = symbol + ".loop." + to_string(region.entry);
            kernel.exit = numbers.at(exit);
            auto bind = [&](const Coordinate &position) {
                auto [row, column] = position;
                auto &step = region.rows.at(row);
                kernel.bindings.push_back(position);
                return column < 0 ? step.reads.at(-column - 1) : step.writes.at(column - 1);
            };
            for (auto &[name, position] : uses) {
                if (!needed(entry, name)) continue;
                if (!initialized(entry, name)) {
                    pure = false;
                    break;
                }
                region.inputs.push_back(bind(position));
            }
            if (!pure) continue;
            for (auto &[name, position] : definitions)
                if (needed(exit, name)) region.outputs.push_back(bind(position));
            if (region.outputs.empty()) continue;
            region.rows[kernel.exit].target = "_return";
            kernel.functions.push_back(std::move(region));
            kernels.push_back(std::move(kernel));
            covered.insert(body.begin(), body.end());
        }
        return kernels;
    }
};

vector<Kernel> extractLoops(const Function &function, const string &symbol) {
    return Flow(function).extract(symbol);
}
}
