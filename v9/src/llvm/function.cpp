#include "lowering.hpp"
#include <rwkernel_argument.h>
#include <kvspace/kvspace_xvalue.h>
#include <kvlangxvalue/key.h>
#include <kvlangxvalue/kvlangxvalue.h>
#include <cerrno>

namespace v9 {
Value *bindText(Builder &builder, Value *view, Value *data, Value *bytes) {
    auto word = builder.getInt64Ty();
    builder.CreateStore(data, view);
    builder.CreateStore(bytes, builder.CreateConstGEP1_64(word, view, 1));
    return builder.CreatePtrToInt(view, word);
}

Value *bindTextValue(Builder &builder, Value *view, Value *value) {
    auto header = builder.CreateIntToPtr(value, builder.getPtrTy());
    auto data = builder.CreateConstGEP1_64(builder.getInt8Ty(), header, KVSPACE_XVALUE_HEAD_LEN);
    auto bytes = builder.CreateAlignedLoad(builder.getInt64Ty(), header, llvm::Align(1));
    return bindText(builder, view, data, bytes);
}

FunctionLowering::FunctionLowering(Module &module, const Function &function, LiteralPool &literals, uint32_t regionExit,
                                   uint32_t sourceIndex)
    : module(module), function(function), literals(literals), regionExit(regionExit), sourceIndex(sourceIndex),
      body(module.getFunction("body." + function.name)), builder(BasicBlock::Create(module.getContext(), "entry", body)),
      word(builder.getInt64Ty()), imageEnd(body->getArg(body->arg_size() - 4)),
      calls{builder, body, function, slots, written, saved, blocks} {
    allocateSlots();
    bindInputs();
    failure = calls.block("failure");
    builder.SetInsertPoint(failure);
    failureStatus = builder.CreatePHI(builder.getInt32Ty(), 1);
    failureRow = builder.CreatePHI(builder.getInt32Ty(), 1);
}

void FunctionLowering::allocateSlots() {
    memberValue = builder.CreateAlloca(word);
    localWrite = builder.CreateAlloca(builder.getInt8Ty());
    builder.CreateStore(builder.getInt8(0), localWrite);
    omitted = builder.CreateAlloca(builder.getInt8Ty());
    builder.CreateStore(builder.getInt8(RWKERNEL_UNBOUND), omitted);
    for (size_t i = 0; i < function.inputs.size(); ++i) {
        const auto &name = function.inputs[i].name;
        if (function.optional.contains(name))
            unbound[name] = body->getArg(1 + function.inputs.size() + 2 * function.outputs.size() + i);
    }
    if (!regionExit) {
        for (size_t i = 0; i < function.outputs.size(); ++i) {
            auto &output = function.outputs[i];
            auto argument = 1 + function.inputs.size() + i;
            auto tag = body->getArg(argument + function.outputs.size());
            if (function.frameWords) {
                slots[output.name] = builder.CreateAlloca(word);
            } else {
                slots[output.name] = body->getArg(argument);
                written[output.name] = tag;
            }
            if (function.optional.contains(output.name)) {
                auto state = builder.CreateLoad(builder.getInt8Ty(), tag);
                unbound[output.name] = builder.CreateICmpEQ(state, builder.getInt8(RWKERNEL_UNBOUND));
            }
            if (function.conditionalWrites.contains(output.name)) continue;
            if (((function.optional.contains(output.name) || loopInput(output.type) == RWKERNEL_READ_ARRAY) &&
                 !function.outputsNeedingInitialValues.contains(output.name)) ||
                function.unprovenWrites.contains(output.name)) {
                pending[output.name] = builder.CreateAlloca(builder.getInt1Ty());
                builder.CreateStore(builder.getTrue(), pending.at(output.name));
            }
        }
    }
    auto allocate = [&](const string &name) {
        if (!slots.contains(name)) slots[name] = builder.CreateAlloca(word);
    };
    for (auto &input : function.inputs) allocate(input.name);
    auto allocateText = [&] { return builder.CreateAlloca(word, builder.getInt64(2)); };
    auto allocateField = [&](const Operand &operand) {
        if (operand.field.empty()) return;
        auto path = literals.address(builder, imageEnd, operand.field + operand.type + '\0');
        auto binding = loopInput(operand.type);
        size_t size = rwkernel_group_binding(binding)  ? sizeof(KVLangGroupBinding)
                      : binding == RWKERNEL_READ_ARRAY ? sizeof(KVLangArrayBinding)
                                                       : 0;
        auto result = size ? builder.CreateAlloca(word, builder.getInt64(size / sizeof(uint64_t))) : memberValue;
        fields.emplace(&operand, std::pair{path, result});
    };
    for (auto &[row, step] : function.rows) {
        if (step.target == "ndarray/_shape" && !saved.contains(step.writes.front().name))
            saved[step.writes.front().name] = builder.CreateAlloca(
                word, builder.getInt64(offsetof(KVLangArrayBinding, dimensions) / sizeof(uint64_t) + 1));
        for (auto &input : step.reads) {
            allocateField(input);
            if ((step.function && utf32Literal(input)) || (input.isMember() && input.type == "[]char/utf32"))
                textViews[&input] = allocateText();
        }
        for (auto &output : step.writes) {
            allocate(output.name);
            allocateField(output);
            if (output.type == "[]char/utf32" && output.name != "_" && !saved.contains(output.name)) {
                auto slot = slots.at(output.name);
                if (output.name.starts_with('*'))
                    saved[output.name] = builder.CreateLoad(builder.getPtrTy(), slot);
                else {
                    saved[output.name] = allocateText();
                    builder.CreateStore(saved.at(output.name), slot);
                }
            }
        }
        blocks[row] = BasicBlock::Create(module.getContext(), "row" + to_string(row), body);
    }
    for (const auto &[name, slot] : slots) {
        if (!function.conditionalLocals.contains(name) && !function.frameLocals.contains(name)) continue;
        written[name] = builder.CreateAlloca(builder.getInt8Ty());
        builder.CreateStore(builder.getInt8(RWKERNEL_UNINITIALIZED), written[name]);
    }
    for (const auto &[name, coordinate] : function.frameLocals)
        if (!saved.contains(name))
            saved[name] = uint8_t(coordinate) == RWKERNEL_INTEGER_MAP ? builder.CreateAlloca(word) : slots.at(name);
}

void FunctionLowering::bindInputs() {
    if (recursive()) {
        size_t position = RWKERNEL_ARGUMENTS + function.inputs.size();
        for (const auto &name : function.optional) {
            Value *initial = builder.CreateZExt(unbound.at(name), word);
            Value *binding;
            if (function.frameWords) {
                binding = calls.field(position++);
                auto fresh = builder.CreateICmpEQ(calls.load(calls.field(RWKERNEL_DEPTH)), builder.getInt64(0));
                initial = builder.CreateSelect(fresh, initial, calls.load(binding));
            } else {
                binding = builder.CreateAlloca(word);
            }
            builder.CreateStore(initial, binding);
            slots[name.substr(1)] = binding;
        }
    }
    if (function.frameWords)
        calls.enter();
    else
        for (size_t i = 0; i < function.inputs.size(); ++i)
            builder.CreateStore(body->getArg(i + 1), slots.at(function.inputs[i].name));
    rejectIf(builder, builder.CreateICmpUGT(body->getArg(0), builder.getInt32(RWKERNEL_MAXIMUM_DEPTH)),
             builder.getInt32(-EOVERFLOW));
    depth = builder.CreateAdd(body->getArg(0), builder.getInt32(1));
    traceDepth = builder.CreateAlloca(builder.getInt32Ty());
    builder.CreateStore(body->getArg(body->arg_size() - 3), traceDepth);
    for (size_t i = 0; regionExit && i < function.outputs.size(); ++i) {
        auto &output = function.outputs[i];
        bool array = loopInput(output.type) == RWKERNEL_READ_ARRAY;
        bool parameter = output.name.starts_with("*[0,");
        if (array || function.outputsNeedingInitialValues.contains(output.name) || rwkernel_group_binding(loopInput(output.type))) {
            auto address = body->getArg(1 + function.inputs.size() + i);
            builder.CreateStore(builder.CreateLoad(word, address), slots.at(output.name));
        } else if (std::ranges::find(function.inputs, output.name, &Operand::name) == function.inputs.end()) {
            builder.CreateStore(builder.getInt64(0), slots.at(output.name));
        }
        Value *initial = builder.getInt8(0);
        if (parameter) {
            auto tag = body->getArg(1 + function.inputs.size() + function.outputs.size() + i);
            auto state = builder.CreateLoad(builder.getInt8Ty(), tag);
            if (function.optional.contains(output.name))
                unbound[output.name] = builder.CreateICmpEQ(state, builder.getInt8(RWKERNEL_UNBOUND));
            if (function.outputsNeedingInitialValues.contains(output.name))
                initial = builder.CreateSelect(builder.CreateICmpEQ(state, builder.getInt8(RWKERNEL_UNINITIALIZED)), state,
                                               initial);
        }
        written[output.name] = builder.CreateAlloca(builder.getInt8Ty());
        builder.CreateStore(initial, written[output.name]);
    }
    builder.CreateBr(blocks.at(function.entry));
}

Value *FunctionLowering::logicalDepth() {
    auto base = builder.CreateLoad(builder.getInt32Ty(), traceDepth);
    if (!function.frameWords) return base;
    auto active = calls.load(calls.field(RWKERNEL_DEPTH));
    return builder.CreateAdd(base, builder.CreateTrunc(active, builder.getInt32Ty()));
}

Value *FunctionLowering::missingBinding(const string &name) {
    return recursive() ? builder.CreateICmpNE(calls.load(slots.at(name.substr(1))), builder.getInt64(0)) : unbound.at(name);
}

void FunctionLowering::finish(uint32_t resume) {
    for (size_t i = 0; regionExit && i < function.outputs.size(); ++i) {
        if (i == function.outputCount()) {
            auto save = calls.block("exit.locals");
            auto skip = calls.block("exit.direct");
            builder.CreateCondBr(builder.CreateIsNull(body->getArg(body->arg_size() - 2)), skip, save);
            builder.SetInsertPoint(skip);
            builder.CreateRet(builder.getInt32(resume));
            builder.SetInsertPoint(save);
        }
        auto &output = function.outputs[i];
        bool array = loopInput(output.type) == RWKERNEL_READ_ARRAY;
        auto index = 1 + function.inputs.size() + i;
        if (!array && !rwkernel_group_binding(loopInput(output.type)))
            builder.CreateStore(builder.CreateLoad(word, slots.at(output.name)), body->getArg(index));
        Value *tag = builder.getInt8(scalar(output.type));
        if (written.contains(output.name)) tag = builder.CreateLoad(builder.getInt8Ty(), written.at(output.name));
        builder.CreateStore(tag, body->getArg(index + function.outputs.size()));
    }
    if (regionExit && !function.frameLocals.empty()) {
        auto done = calls.block("exit");
        calls.capture(builder.getInt32(0), builder.getInt32(resume), true, done);
        builder.SetInsertPoint(done);
    }
    builder.CreateRet(builder.getInt32(resume));
}

void FunctionLowering::propagate(Value *condition, Value *status, uint32_t row, uint64_t origin) {
    auto failed = calls.block("failed");
    auto next = calls.block("success");
    builder.CreateCondBr(condition, failed, next);
    builder.SetInsertPoint(failed);
    if (origin) builder.CreateStore(builder.getInt64(origin), body->getArg(body->arg_size() - 1));
    failureStatus->addIncoming(status, failed);
    failureRow->addIncoming(builder.getInt32(row), failed);
    builder.CreateBr(failure);
    builder.SetInsertPoint(next);
}

void FunctionLowering::failAtRow(Value *condition, Value *status, uint32_t row) {
    if (!function.writesElements) return propagate(condition, status, row, location(row));
    auto resume = calls.block("resume");
    auto success = calls.block("success");
    builder.CreateCondBr(condition, resume, success);
    builder.SetInsertPoint(resume);
    finish(row);
    builder.SetInsertPoint(success);
}

void FunctionLowering::requireBinding(const string &name, uint32_t row) {
    if (unbound.contains(name)) failAtRow(missingBinding(name), builder.getInt32(-ENOLINK), row);
}

void FunctionLowering::proveAssigned(Value *missing, const string &symbol) {
    auto unassigned = calls.block("unassigned");
    auto success = calls.block("assigned");
    builder.CreateCondBr(missing, unassigned, success);
    builder.SetInsertPoint(unassigned);
    auto check = module.getOrInsertFunction(symbol, builder.getInt32Ty());
    builder.CreateRet(builder.CreateCall(check));
    builder.SetInsertPoint(success);
}

Value *FunctionLowering::loadOperand(const Operand &value, uint32_t row, int column) {
    if (value.name == "_") return builder.getInt64(0);
    if (value.name.empty()) return builder.getInt64(value.bits);
    requireBinding(value.name, row);
    if ((!value.isMember() && function.outputsNeedingInitialValues.contains(value.name) && scalar(value.type)) ||
        (column < 0 && !value.isMember() && loopInput(value.type) == RWKERNEL_READ_ARRAY && written.contains(value.name)) ||
        function.conditionalLocals.contains(value.name)) {
        auto state = builder.CreateLoad(builder.getInt8Ty(), written.at(value.name));
        auto missing = builder.CreateICmpEQ(state, builder.getInt8(RWKERNEL_UNINITIALIZED));
        Coordinate coordinate{row, column};
        if (function.unprovenReads.contains(coordinate))
            proveAssigned(missing, readProof(function, coordinate));
        else
            failAtRow(missing, builder.getInt32(-ENOENT), row);
    }
    auto argument = builder.CreateLoad(word, slots.at(value.name));
    if (loopInput(value.type) == RWKERNEL_READ_ARRAY &&
        (written.contains(value.name) || function.outputsNeedingInitialValues.contains(value.name)))
        failAtRow(builder.CreateIsNull(argument), builder.getInt32(-ENOENT), row);
    if (!value.isMember()) return argument;
    auto pointer = builder.getPtrTy();
    if (value.memberIndex) {
        auto read = module.getOrInsertFunction(integerMemberLookup, builder.getInt32Ty(), pointer, word, pointer);
        auto status = builder.CreateCall(
            read, {builder.CreateIntToPtr(argument, pointer), builder.getInt64(*value.memberIndex), memberValue});
        failAtRow(builder.CreateICmpNE(status, builder.getInt32(0)), status, row);
        return builder.CreateLoad(word, memberValue);
    }
    auto [path, result] = fields.at(&value);
    auto type = builder.CreateConstGEP1_64(builder.getInt8Ty(), path, value.field.size());
    auto read =
        module.getOrInsertFunction(structureFieldLookup, builder.getInt32Ty(), pointer, pointer, word, pointer, pointer);
    auto status = builder.CreateCall(
        read, {builder.CreateIntToPtr(argument, pointer), path, builder.getInt64(value.field.size()), type, result});
    failAtRow(builder.CreateICmpNE(status, builder.getInt32(0)), status, row);
    if (rwkernel_group_binding(loopInput(value.type)) || loopInput(value.type) == RWKERNEL_READ_ARRAY)
        return builder.CreatePtrToInt(result, word);
    auto fieldValue = builder.CreateLoad(word, result);
    if (value.type == "[]char/utf32") return bindTextValue(builder, textViews.at(&value), fieldValue);
    return fieldValue;
}

void FunctionLowering::finishFailure(bool captureFrames) {
    builder.SetInsertPoint(failure);
    if (!captureFrames || !failureRow->getNumIncomingValues()) {
        builder.CreateRet(failureStatus);
        return;
    }
    auto returnBlock = calls.block("failure.return");
    auto resume = function.frameWords ? calls.block("failure.caller") : returnBlock;
    calls.capture(logicalDepth(), failureRow, true, resume);
    if (function.frameWords) {
        builder.SetInsertPoint(resume);
        auto unwind = calls.block("failure.unwind");
        auto activeDepth = calls.load(calls.field(RWKERNEL_DEPTH));
        builder.CreateCondBr(builder.CreateICmpEQ(activeDepth, builder.getInt64(0)), returnBlock, unwind);
        builder.SetInsertPoint(unwind);
        auto previous = builder.CreateSub(activeDepth, builder.getInt64(1));
        auto record = calls.frame(previous);
        builder.CreateStore(previous, calls.field(RWKERNEL_DEPTH));
        calls.restore(calls.savedLocals(record));
        failureRow->addIncoming(builder.CreateTrunc(calls.load(record), builder.getInt32Ty()), unwind);
        failureStatus->addIncoming(failureStatus, unwind);
        builder.CreateBr(failure);
    }
    builder.SetInsertPoint(returnBlock);
    builder.CreateRet(failureStatus);
}

void FunctionLowering::emit(bool captureFrames) && {
    for (const auto &[row, step] : function.rows) emitInstruction(row, step);
    finishFailure(captureFrames);
}
}
