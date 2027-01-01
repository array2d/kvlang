#include "lowering.hpp"
#include <rwkernel_argument.h>
#include <kvlangxvalue/kvlangxvalue.h>
#include <cerrno>
#include <clang/Analysis/FlowSensitive/Arena.h>
#include <clang/Analysis/FlowSensitive/WatchedLiteralsSolver.h>
#include <llvm/IR/Dominators.h>
#include <llvm/IR/InstIterator.h>
#include <llvm/IR/Verifier.h>
#include <llvm/Transforms/Utils/Local.h>

namespace v9 {
void rejectIf(Builder &builder, Value *condition, Value *status) {
    auto function = builder.GetInsertBlock()->getParent();
    auto failure = BasicBlock::Create(builder.getContext(), "failure", function);
    auto next = BasicBlock::Create(builder.getContext(), "success", function);
    builder.CreateCondBr(condition, failure, next);
    builder.SetInsertPoint(failure);
    builder.CreateRet(status);
    builder.SetInsertPoint(next);
}

string readProof(const Function &function, Coordinate location) {
    return "kvlang.unassigned." + instructionKey(function.name, location.first, location.second);
}

string writeProof(const Function &function, const string &name) {
    return "kvlang.unwritten." + function.name + "/" + name;
}

Value *LiteralPool::address(Builder &builder, Value *end, const string &bytes) {
    auto [entry, inserted] = distances.try_emplace(bytes, length + bytes.size());
    if (inserted) length = entry->second;
    return builder.CreateConstGEP1_64(builder.getInt8Ty(), end, -entry->second);
}

void LiteralPool::append(Bytes &image) const {
    image.resize(image.size() + length);
    for (const auto &[bytes, distance] : distances)
        std::memcpy(image.data() + image.size() - distance, bytes.data(), bytes.size());
}

llvm::Function *buildModule(Module &module, const Kernel &kernel, Diagnostics &diagnostics, LiteralPool &literals) {
    auto &context = module.getContext();
    Builder builder(context);
    auto word = builder.getInt64Ty();
    auto pointer = builder.getPtrTy();
    auto status = builder.getInt32Ty();
    if (kernel.standalone()) return importImplementation(module, kernel.implementations.front(), 0, diagnostics, true);
    for (size_t i = 0; i < kernel.implementations.size(); ++i)
        importImplementation(module, kernel.implementations[i], i, diagnostics, false);
    for (auto &function : kernel.functions) {
        vector<llvm::Type *> types{status};
        types.insert(types.end(), function.inputs.size(), word);
        types.insert(types.end(), 2 * function.outputs.size(), pointer);
        types.insert(types.end(), function.inputs.size(), builder.getInt1Ty());
        types.push_back(pointer);
        types.push_back(status);
        types.insert(types.end(), 2, pointer);
        auto signature = llvm::FunctionType::get(status, types, false);
        auto body = llvm::Function::Create(signature, llvm::GlobalValue::InternalLinkage, "body." + function.name, module);
        body->addFnAttr(llvm::Attribute::AlwaysInline);
    }
    auto &root = kernel.functions.front();
    for (auto &function : kernel.functions) {
        auto source = std::ranges::find(kernel.sources, function.name, &std::pair<string, int64_t>::first);
        auto regionExit = kernel.region() && &function == &root ? *kernel.exits.begin() : 0;
        FunctionLowering(module, function, literals, regionExit, source - kernel.sources.begin() + 1)
            .emit(!kernel.region());
    }
    vector<llvm::Type *> parameters(7, pointer);
    auto signature = llvm::FunctionType::get(status, parameters, false);
    auto symbol = kernel.name.substr(kernel.name.rfind('/') + 1);
    auto entry = llvm::Function::Create(signature, llvm::GlobalValue::ExternalLinkage, symbol, module);
    builder.SetInsertPoint(BasicBlock::Create(context, "entry", entry));
    vector<Value *> arguments{builder.getInt32(1)}, unbound;
    for (size_t i = 0; i < root.inputs.size(); ++i) {
        auto address = builder.CreateConstGEP1_64(word, entry->getArg(0), i);
        Value *input = builder.CreateLoad(word, address);
        Value *missing = builder.getFalse();
        if (root.optional.contains(root.inputs[i].name)) {
            auto pointer = builder.CreateConstGEP1_64(builder.getInt8Ty(), entry->getArg(2), i);
            auto tag = builder.CreateLoad(builder.getInt8Ty(), pointer);
            missing = builder.CreateICmpEQ(tag, builder.getInt8(RWKERNEL_UNBOUND));
            input = builder.CreateSelect(missing, builder.getInt64(0), input);
        }
        unbound.push_back(missing);
        if (root.inputs[i].type == "[]char/utf32" && root.inputs[i].measurement == Measurement::None) {
            auto view = builder.CreateAlloca(word, builder.getInt64(2));
            auto present = BasicBlock::Create(context, "text.bound", entry);
            auto next = BasicBlock::Create(context, "text.ready", entry);
            builder.CreateCondBr(missing, next, present);
            builder.SetInsertPoint(present);
            bindTextValue(builder, view, input);
            builder.CreateBr(next);
            builder.SetInsertPoint(next);
            input = builder.CreatePtrToInt(view, word);
        }
        if (root.inputs[i].type == "bool" || root.inputs[i].scalarView == RWKERNEL_BOOL) {
            input = builder.CreateFreeze(input);
            rejectIf(builder, builder.CreateICmpUGT(input, builder.getInt64(1)), builder.getInt32(-EINVAL));
        }
        arguments.push_back(input);
    }
    for (size_t i = 0; i < root.outputs.size(); ++i)
        arguments.push_back(builder.CreateConstGEP1_64(word, entry->getArg(1), i));
    for (size_t i = 0; i < root.outputs.size(); ++i)
        arguments.push_back(builder.CreateConstGEP1_64(builder.getInt8Ty(), entry->getArg(2), root.inputs.size() + i));
    arguments.insert(arguments.end(), unbound.begin(), unbound.end());
    arguments.push_back(entry->getArg(6));
    arguments.push_back(builder.getInt32(0));
    arguments.push_back(entry->getArg(5));
    arguments.push_back(entry->getArg(4));
    Value *result = builder.CreateCall(module.getFunction("body." + root.name), arguments);
    if (kernel.region() && !root.writesElements)
        result =
            builder.CreateSelect(builder.CreateICmpSGE(result, builder.getInt32(0)), result, builder.getInt32(-ENOEXEC));
    builder.CreateRet(result);
    if (llvm::verifyModule(module, &llvm::errs())) throw runtime_error("invalid LLVM module");
    return entry;
}

string bindCalls(llvm::Function &entry) {
    std::map<string, unsigned> slots;
    string names;
    for (auto &instruction : llvm::instructions(entry)) {
        auto call = llvm::dyn_cast<llvm::CallInst>(&instruction);
        if (!call) continue;
        auto intrinsic = call->getIntrinsicID();
        if (intrinsic == llvm::Intrinsic::memset || intrinsic == llvm::Intrinsic::memcpy) {
            if (!llvm::isa<llvm::ConstantInt>(call->getArgOperand(2)))
                throw Unsupported("variable-length memory operation requires runtime dispatch");
            auto operation = intrinsic == llvm::Intrinsic::memset ? llvm::Intrinsic::memset_inline : llvm::Intrinsic::memcpy_inline;
            call->setCalledFunction(llvm::Intrinsic::getOrInsertDeclaration(
                entry.getParent(), operation, call->getType(), call->getFunctionType()->params()));
            continue;
        }
        if (auto target = call->getCalledFunction();
            target && (target->getName() == integerMemberLookup || target->getName() == integerMemberStore ||
                       target->getName() == structureFieldLookup || target->getName() == allocateArrayOutput ||
                       target->getName() == "kvlang.failure.frame")) {
            Builder builder(call);
            auto offset = target->getName() == allocateArrayOutput ? sizeof(KVLangArrayBinding)
                        : target->getName() == integerMemberStore ? sizeof(void *) : 0;
            auto address = builder.CreateConstGEP1_64(builder.getInt8Ty(), call->getArgOperand(0), offset);
            call->setCalledOperand(builder.CreateLoad(builder.getPtrTy(), address));
            continue;
        }
        auto name = mathFunctionName(*call);
        if (name.empty()) {
            auto callee = call->getCalledFunction();
            if (callee && callee->isIntrinsic()) continue;
            throw Unsupported("unbound external call: " + (callee ? callee->getName().str() : "indirect"));
        }
        auto [position, added] = slots.emplace(name, slots.size());
        if (added) names.append(name).push_back('\0');
        Builder builder(call);
        auto address = builder.CreateConstGEP1_64(builder.getPtrTy(), entry.getArg(3), position->second);
        call->setCalledOperand(builder.CreateLoad(builder.getPtrTy(), address));
    }
    if (!names.empty()) entry.setAttributes({});
    return names;
}

class AssignmentProof {
    using Formula = clang::dataflow::Formula;
    llvm::DominatorTree dominance;
    clang::dataflow::Arena arena;
    clang::dataflow::WatchedLiteralsSolver solver{100'000};
    llvm::DenseMap<Value *, const Formula *> predicates;

    const Formula &nonzero(Value *value) {
        if (auto number = llvm::dyn_cast<llvm::ConstantInt>(value)) return arena.makeLiteral(!number->isZero());
        if (llvm::isa<llvm::UndefValue>(value)) return arena.makeAtomRef(arena.makeAtom());
        if (auto known = predicates.lookup(value)) return *known;
        auto &result = expression(value);
        predicates[value] = &result;
        return result;
    }

    const Formula &expression(Value *value) {
        if (auto test = llvm::dyn_cast<llvm::ICmpInst>(value); test && test->isEquality()) {
            auto left = test->getOperand(0), right = test->getOperand(1);
            auto constant = llvm::dyn_cast<llvm::ConstantInt>(right);
            if (left->getType()->isIntegerTy(1) || (constant && constant->isZero())) {
                auto &same = arena.makeEquals(nonzero(left), nonzero(right));
                return test->getPredicate() == llvm::CmpInst::ICMP_EQ ? same : arena.makeNot(same);
            }
        }
        if (auto operation = llvm::dyn_cast<llvm::BinaryOperator>(value)) {
            auto left = operation->getOperand(0), right = operation->getOperand(1);
            if (operation->getOpcode() == llvm::Instruction::Or) return arena.makeOr(nonzero(left), nonzero(right));
            if (value->getType()->isIntegerTy(1)) {
                if (operation->getOpcode() == llvm::Instruction::And) return arena.makeAnd(nonzero(left), nonzero(right));
                if (operation->getOpcode() == llvm::Instruction::Xor)
                    return arena.makeNot(arena.makeEquals(nonzero(left), nonzero(right)));
            }
        }
        return arena.makeAtomRef(arena.makeAtom());
    }

  public:
    explicit AssignmentProof(llvm::Function &entry) : dominance(entry) {}

    bool impossible(BasicBlock *block) {
        vector<const Formula *> conditions;
        for (auto node = dominance.getNode(block); node; node = node->getIDom()) {
            auto parent = node->getBlock();
            auto branch = llvm::dyn_cast<llvm::CondBrInst>(parent->getTerminator());
            if (!branch || branch->getSuccessor(0) == branch->getSuccessor(1)) continue;
            for (unsigned side = 0; side < 2; ++side) {
                if (!dominance.dominates(llvm::BasicBlockEdge(parent, branch->getSuccessor(side)), block)) continue;
                auto &test = nonzero(branch->getCondition());
                conditions.push_back(side ? &arena.makeNot(test) : &test);
            }
        }
        return solver.solve(conditions).getStatus() == clang::dataflow::Solver::Result::Status::Unsatisfiable;
    }
};

bool proveAssignments(Module &module, llvm::Function &entry, const Kernel &kernel) {
    std::optional<AssignmentProof> proof;
    vector<llvm::CallInst *> dead;
    auto proven = [&](const string &symbol) {
        auto check = module.getFunction(symbol);
        if (!check || check->use_empty()) return true;
        if (!proof) proof.emplace(entry);
        for (auto use : check->users()) {
            auto call = llvm::dyn_cast<llvm::CallInst>(use);
            if (!call || call->getFunction() != &entry || !proof->impossible(call->getParent())) return false;
            dead.push_back(call);
        }
        return true;
    };
    for (auto &function : kernel.functions) {
        for (auto location : function.unprovenReads) {
            if (proven(readProof(function, location))) continue;
            auto [row, column] = location;
            const string &name = function.rows.at(row).reads.at(-column - 1).name;
            throw Failure("cannot prove assignment to " + name + " before this read", "unassigned",
                          instructionKey(function.name, row, column));
        }
        for (auto &[name, row] : function.unprovenWrites) {
            if (proven(writeProof(function, name))) continue;
            auto origin = "/lib/" + function.name + "/.param/" + name.substr(1);
            Failure missing("cannot prove a required output is written on every normal return path", "missing-write",
                            origin);
            missing.notes.push_back({instructionKey(function.name, row), "return may be reached without writing " + name});
            throw missing;
        }
    }
    for (auto call : dead) llvm::changeToUnreachable(call);
    return !dead.empty();
}
}
