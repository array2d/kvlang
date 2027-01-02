#include "lowering.hpp"
#include <rwkernel_argument.h>
#include <llvm/Support/Endian.h>
#include <kvlangxvalue/kvlangxvalue.h>
#include <cerrno>

namespace v9 {
static Value *unpackFloat(Builder &builder, Value *bits, llvm::Type *type) {
    if (type->isFloatTy()) bits = builder.CreateTrunc(bits, builder.getInt32Ty());
    return builder.CreateBitCast(bits, type);
}

static Value *packFloat(Builder &builder, Value *number) {
    auto bits = number->getType()->isFloatTy() ? builder.getInt32Ty() : builder.getInt64Ty();
    return builder.CreateZExtOrBitCast(builder.CreateBitCast(number, bits), builder.getInt64Ty());
}

Value *computeScalar(Builder &builder, Module &module, const Instruction &step, vector<Value *> values) {
    auto &name = step.target;
    if (!step.implementation.empty()) {
        auto callee = module.getFunction(step.implementation);
        for (size_t i = 0; i < values.size(); ++i)
            if (auto type = callee->getArg(i)->getType(); type->isFloatingPointTy())
                values[i] = unpackFloat(builder, values[i], type);
        auto result = builder.CreateCall(callee, values);
        return result->getType()->isFloatingPointTy() ? packFloat(builder, result) : result;
    }
    auto left = values[0];
    if (name == "_copy" || name == "xvalue/_bodylen") return left;
    const auto &type = step.reads.front().type;
    if (type == "float32" || type == "float64") {
        auto floating = type == "float32" ? builder.getFloatTy() : builder.getDoubleTy();
        auto first = unpackFloat(builder, left, floating);
        auto bits = [&](Value *result) { return packFloat(builder, result); };
        if (name == "_neg") return bits(builder.CreateFNeg(first));
        auto second = unpackFloat(builder, values.at(1), floating);
        if (name == "_add") return bits(builder.CreateFAdd(first, second));
        if (name == "_sub") return bits(builder.CreateFSub(first, second));
        if (name == "_mul") return bits(builder.CreateFMul(first, second));
        if (name == "_div") return bits(builder.CreateFDiv(first, second));
        using Predicate = llvm::CmpInst;
        static const std::map<string, Predicate::Predicate> predicates{
            {"_eq", Predicate::FCMP_OEQ}, {"_neq", Predicate::FCMP_UNE}, {"_lt", Predicate::FCMP_OLT},
            {"_le", Predicate::FCMP_OLE}, {"_gt", Predicate::FCMP_OGT},  {"_ge", Predicate::FCMP_OGE}};
        return builder.CreateZExt(builder.CreateFCmp(predicates.at(name), first, second), builder.getInt64Ty());
    }
    if (name == "_neg") return builder.CreateNeg(left);
    if (step.reads.front().type == "bool") {
        auto first = builder.CreateIsNotNull(left);
        auto bits = [&](Value *result) { return builder.CreateZExt(result, builder.getInt64Ty()); };
        if (name == "_not") return bits(builder.CreateNot(first));
        auto second = builder.CreateIsNotNull(values.at(1));
        if (name == "_and") return bits(builder.CreateAnd(first, second));
        if (name == "_or") return bits(builder.CreateOr(first, second));
        if (name == "_eq") return bits(builder.CreateICmpEQ(first, second));
        if (name == "_neq") return bits(builder.CreateICmpNE(first, second));
        throw Unsupported("unsupported boolean operation " + name);
    }
    auto right = values.at(1);
    if (name == "_div" || name == "_mod") {
        auto negative = builder.CreateICmpEQ(right, builder.getInt64(-1));
        auto safe = builder.CreateSelect(negative, builder.getInt64(1), right);
        if (name == "_mod") return builder.CreateSRem(left, safe);
        return builder.CreateSelect(negative, builder.CreateNeg(left), builder.CreateSDiv(left, safe));
    }
    if (name == "_shl") return builder.CreateShl(left, builder.CreateAnd(right, 63));
    if (name == "_shr") return builder.CreateAShr(left, builder.CreateAnd(right, 63));
    if (name == "_add") return builder.CreateAdd(left, right);
    if (name == "_sub") return builder.CreateSub(left, right);
    if (name == "_mul") return builder.CreateMul(left, right);
    if (name == "_bitand") return builder.CreateAnd(left, right);
    if (name == "_bitor") return builder.CreateOr(left, right);
    if (name == "_bitxor") return builder.CreateXor(left, right);
    using Predicate = llvm::CmpInst;
    static const std::map<string, Predicate::Predicate> predicates{
        {"_eq", Predicate::ICMP_EQ},  {"_neq", Predicate::ICMP_NE}, {"_lt", Predicate::ICMP_SLT},
        {"_le", Predicate::ICMP_SLE}, {"_gt", Predicate::ICMP_SGT}, {"_ge", Predicate::ICMP_SGE}};
    return builder.CreateZExt(builder.CreateICmp(predicates.at(name), left, right), builder.getInt64Ty());
}

void FunctionLowering::emitReturn(uint32_t row) {
    for (size_t i = 0; i < function.outputs.size(); ++i) {
        auto &name = function.outputs[i].name;
        if (!pending.contains(name)) continue;
        auto missing = builder.CreateLoad(builder.getInt1Ty(), pending.at(name));
        if (function.unprovenWrites.contains(name)) {
            proveAssigned(missing, writeProof(function, name));
        } else {
            auto required = unbound.contains(name) ? builder.CreateNot(missingBinding(name)) : builder.getTrue();
            propagate(builder.CreateAnd(missing, required), builder.getInt32(-ENODATA), row, location(-int32_t(i + 1)));
        }
        if (function.frameWords) builder.CreateStore(builder.getTrue(), pending.at(name));
    }
    if (function.frameWords)
        calls.pop();
    else
        finish(regionExit && row != regionExit ? row : 0);
}

void FunctionLowering::emitTailCall(uint32_t row, const Instruction &step, const vector<Value *> &arguments) {
    for (auto &output : step.writes) requireBinding(output.name, row);
    for (auto &[name, missing] : pending) builder.CreateStore(builder.getTrue(), missing);
    if (function.traceTail) {
        auto tail = calls.block("tail");
        auto active = logicalDepth();
        calls.capture(active, builder.getInt32(row), false, tail);
        builder.SetInsertPoint(tail);
        builder.CreateStore(builder.CreateAdd(active, builder.getInt32(1)), traceDepth);
    }
    for (auto &[name, marker] : written)
        if (function.conditionalLocals.contains(name) || function.frameLocals.contains(name))
            builder.CreateStore(builder.getInt8(RWKERNEL_UNINITIALIZED), marker);
    calls.bindInputs(step, arguments);
    builder.CreateBr(blocks.at(function.entry));
}

void FunctionLowering::emitTextAccess(uint32_t row, const Instruction &step, const vector<Value *> &arguments) {
    requireBinding(step.writes.front().name, row);
    auto view = [&](size_t index) -> std::pair<Value *, Value *> {
        auto &text = step.reads[index];
        if (text.name.empty())
            return {literals.address(builder, imageEnd, text.characters), builder.getInt64(text.characters.size())};
        auto slice = builder.CreateIntToPtr(arguments[index], builder.getPtrTy());
        return {builder.CreateLoad(builder.getPtrTy(), slice), calls.load(calls.address(slice, 1))};
    };
    const auto &text = step.reads.front();
    Value *result = arguments[0];
    if (step.target == "_copy") {
        auto [data, bytes] = view(0);
        result = bindText(builder, saved.at(step.writes.front().name), data, bytes);
    } else if (step.target == "string/_slice") {
        auto [data, bytes] = view(0);
        auto start = arguments[1], end = arguments[2];
        auto invalid =
            builder.CreateOr(builder.CreateICmpUGT(start, end), builder.CreateICmpUGT(end, builder.CreateLShr(bytes, 2)));
        failAtRow(invalid, builder.getInt32(-ERANGE), row);
        auto begin = builder.CreateGEP(builder.getInt32Ty(), data, start);
        auto length = builder.CreateShl(builder.CreateSub(end, start), 2);
        result = bindText(builder, saved.at(step.writes.front().name), begin, length);
    } else if (utf32Pair(step.target)) {
        auto [left, first] = view(0);
        auto [right, second] = view(1);
        result = builder.CreateCall(module.getFunction(step.implementation), {left, first, right, second});
    } else if (text.name.empty() && (step.target != "string/_char" || step.reads[1].name.empty())) {
        auto length = text.characters.size() / 4;
        auto index = step.target == "string/_char" ? step.reads[1].bits : 0;
        if (step.target == "string/_len")
            result = builder.getInt64(length);
        else if (index >= length)
            failAtRow(builder.getTrue(), builder.getInt32(-ERANGE), row);
        else
            result = builder.getInt64(llvm::support::endian::read32le(text.characters.data() + 4 * index));
    } else if (text.type != "char/utf32") {
        auto [data, bytes] = view(0);
        result = builder.CreateLShr(bytes, 2);
        if (step.target != "string/_len") {
            auto index = step.target == "string/_char" ? arguments[1] : builder.getInt64(0);
            failAtRow(builder.CreateICmpUGE(index, result), builder.getInt32(-ERANGE), row);
            auto address = builder.CreateGEP(builder.getInt32Ty(), data, index);
            result = builder.CreateZExt(builder.CreateAlignedLoad(builder.getInt32Ty(), address, llvm::Align(1)), word);
        }
    }
    builder.CreateStore(result, slots.at(step.writes.front().name));
}

void FunctionLowering::emitMemberLookup(uint32_t row, const Instruction &step, const vector<Value *> &arguments) {
    auto pointer = builder.getPtrTy();
    auto &output = step.writes.front();
    auto mapping = builder.CreateIntToPtr(arguments[0], pointer);
    auto access = module.getOrInsertFunction(integerMemberLookup, builder.getInt32Ty(), pointer, word, pointer);
    auto status = builder.CreateCall(access, {mapping, arguments[1], memberValue});
    auto present = builder.CreateICmpEQ(status, builder.getInt32(0));
    Value *failure = builder.CreateNot(present);
    if (output.type == "bool")
        failure = builder.CreateAnd(failure, builder.CreateICmpNE(status, builder.getInt32(-ENOENT)));
    bool direct = step.target != "kvlang/_resolvekey" || function.writesElements;
    failAtRow(failure, status, direct ? row : step.successors.front());
    requireBinding(output.name, row);
    if (step.target == "_eq") present = builder.CreateNot(present);
    Value *value = output.type == "bool" ? builder.CreateZExt(present, word) : builder.CreateLoad(word, memberValue);
    builder.CreateStore(value, slots.at(output.name));
}

void FunctionLowering::emitArrayAccess(uint32_t row, const Instruction &step, const vector<Value *> &arguments) {
    auto &output = step.writes.front();
    requireBinding(output.name, row);
    bool write = step.target == "ndarray/_set";
    auto view = builder.CreateIntToPtr(write ? loadOperand(output, row) : arguments[0], builder.getPtrTy());
    auto field = [&](size_t offset) -> Value * {
        return builder.CreateLoad(word, builder.CreateConstGEP1_64(builder.getInt8Ty(), view, offset));
    };
    if (step.target == "ndarray/_shape") {
        auto axes = builder.CreateConstGEP1_64(builder.getInt8Ty(), view, offsetof(KVLangArrayBinding, dimensions));
        calls.bindShape(output.name, axes, field(offsetof(KVLangArrayBinding, rank)));
    } else if (step.target == "ndarray/_numel") {
        builder.CreateStore(field(offsetof(KVLangArrayBinding, elements)), slots.at(output.name));
    } else {
        auto rank = step.reads.size() - 1;
        const auto &arrayType = (write ? output : step.reads.front()).type;
        bool variable = arrayType.starts_with("[+]");
        Value *axes = variable ? field(offsetof(KVLangArrayBinding, rank)) : nullptr;
        Value *offset = builder.getInt64(0);
        for (size_t axis = 0; axis < rank; ++axis) {
            if (variable) failAtRow(builder.CreateICmpULE(axes, builder.getInt64(axis)), builder.getInt32(-EINVAL), row);
            auto width = step.dimensions.empty() ? field(offsetof(KVLangArrayBinding, dimensions) + sizeof(int64_t) * axis)
                                                 : builder.getInt64(step.dimensions[axis]);
            auto index = arguments[axis + !write];
            failAtRow(builder.CreateICmpUGE(index, width), builder.getInt32(-ERANGE), row);
            offset = builder.CreateAdd(builder.CreateMul(offset, width), index);
        }
        if (variable) failAtRow(builder.CreateICmpNE(axes, builder.getInt64(rank)), builder.getInt32(-EINVAL), row);
        if (write && !regionExit && !output.isMember() && output.name.starts_with("*[0,") && written.contains(output.name)) {
            auto state = builder.CreateLoad(builder.getInt8Ty(), written.at(output.name));
            auto allocate = calls.block("array.allocate");
            auto ready = calls.block("array.ready");
            builder.CreateCondBr(builder.CreateICmpEQ(state, builder.getInt8(RWKERNEL_UNINITIALIZED)), allocate, ready);
            builder.SetInsertPoint(allocate);
            auto initialize = module.getOrInsertFunction(allocateArrayOutput, builder.getInt32Ty(), builder.getPtrTy());
            auto status = builder.CreateCall(initialize, {view});
            failAtRow(builder.CreateICmpNE(status, builder.getInt32(0)), status, row);
            builder.CreateBr(ready);
            builder.SetInsertPoint(ready);
        }
        auto array = builder.CreateLoad(builder.getPtrTy(), view);
        auto element = builder.getIntNTy(8 * arrayElementBytes(arrayType));
        auto address = builder.CreateGEP(element, array, offset);
        if (write)
            builder.CreateAlignedStore(builder.CreateZExtOrTrunc(arguments.back(), element), address, llvm::Align(1));
        else
            builder.CreateStore(builder.CreateZExtOrTrunc(builder.CreateAlignedLoad(element, address, llvm::Align(1)), word),
                                slots.at(output.name));
    }
}

void FunctionLowering::emitMemberWrite(uint32_t row, const Instruction &step, Value *memberResult) {
    auto memberIndex = [&](const MemberIndex &key) -> Value * {
        if (auto constant = std::get_if<uint64_t>(&key)) return builder.getInt64(*constant);
        return calls.load(saved.at(std::get<string>(key)));
    };
    const auto &write = *step.memberWrite;
    const auto &output = step.writes.front();
    auto key = memberIndex(write.key);
    for (const auto &source : write.sources)
        failAtRow(builder.CreateICmpEQ(key, memberIndex(source)), builder.getInt32(-EINVAL), row);
    auto pointer = builder.getPtrTy();
    auto target = std::get_if<string>(&write.key);
    auto mapping = builder.CreateIntToPtr(target ? writeGroups.at(*target) : loadOperand(output, row), pointer);
    auto store = module.getOrInsertFunction(integerMemberStore, builder.getInt32Ty(), pointer, word, word);
    auto status = builder.CreateCall(store, {mapping, key, memberResult});
    failAtRow(builder.CreateICmpNE(status, builder.getInt32(0)), status, row);
}

void FunctionLowering::emitCall(uint32_t row, const Instruction &step, vector<Value *> arguments) {
    Value *calleeDepth = depth;
    if (function.frameWords) {
        auto active =
            builder.CreateSub(builder.getInt64(RWKERNEL_MAXIMUM_DEPTH + 2), calls.load(calls.field(RWKERNEL_DEPTH_LIMIT)));
        calleeDepth =
            builder.CreateTrunc(builder.CreateAdd(active, calls.load(calls.field(RWKERNEL_DEPTH))), builder.getInt32Ty());
    }
    arguments.insert(arguments.begin(), calleeDepth);
    for (auto &output : step.writes) {
        requireBinding(output.name, row);
        arguments.push_back(step.memberWrite ? memberValue : slots.at(output.name));
    }
    for (auto &output : step.writes) {
        auto marker = output.name == "_" ? omitted : localWrite;
        arguments.push_back(!step.memberWrite && written.contains(output.name) ? written.at(output.name) : marker);
    }
    for (auto &value : step.reads) arguments.push_back(builder.getInt1(value.name == "_"));
    arguments.push_back(imageEnd);
    arguments.push_back(builder.CreateAdd(logicalDepth(), builder.getInt32(1)));
    arguments.push_back(body->getArg(body->arg_size() - 2));
    arguments.push_back(body->getArg(body->arg_size() - 1));
    auto status = builder.CreateCall(module.getFunction("body." + step.target), arguments);
    propagate(builder.CreateICmpNE(status, builder.getInt32(0)), status, row, 0);
    if (step.memberWrite) emitMemberWrite(row, step, builder.CreateLoad(word, memberValue));
}

void FunctionLowering::emitScalar(uint32_t row, const Instruction &step, vector<Value *> arguments) {
    bool checkBinding = step.target == "_isnullptr";
    Value *result;
    if (checkBinding && regionExit && slots.contains(step.reads.front().name)) {
        result = loadOperand(step.reads.front(), row);
    } else if (numericConversion(step.target) && step.implementation.empty()) {
        result = arguments.front();
        const auto &input = step.reads.front().type;
        if (step.target == "_float64" && input != "float64") {
            auto number = input == "float32"
                              ? builder.CreateFPExt(unpackFloat(builder, result, builder.getFloatTy()), builder.getDoubleTy())
                              : builder.CreateSIToFP(result, builder.getDoubleTy());
            result = packFloat(builder, number);
        } else if (step.target == "_int64" && (input == "float32" || input == "float64")) {
            auto floating = input == "float32" ? builder.getFloatTy() : builder.getDoubleTy();
            auto number = unpackFloat(builder, result, floating);
            auto lower = builder.CreateFCmpOGE(number, llvm::ConstantFP::get(floating, -0x1p63));
            auto upper = builder.CreateFCmpOLT(number, llvm::ConstantFP::get(floating, 0x1p63));
            failAtRow(builder.CreateNot(builder.CreateAnd(lower, upper)), builder.getInt32(-ERANGE), row);
            result = builder.CreateFPToSI(number, word);
        }
    } else if (checkBinding) {
        auto name = "*" + step.reads.front().name;
        result = unbound.contains(name) ? builder.CreateZExt(missingBinding(name), word) : builder.getInt64(0);
    } else {
        if ((step.target == "_div" || step.target == "_mod") && step.reads.front().type == "int64")
            failAtRow(builder.CreateICmpEQ(arguments[1], builder.getInt64(0)), builder.getInt32(-EDOM), row);
        result = computeScalar(builder, module, step, std::move(arguments));
    }
    auto &output = step.writes.front();
    if (!step.implementation.empty() && output.type == "bool")
        failAtRow(builder.CreateICmpUGT(result, builder.getInt64(1)), builder.getInt32(-EINVAL), row);
    requireBinding(output.name, row);
    if (step.memberWrite)
        emitMemberWrite(row, step, result);
    else
        builder.CreateStore(result, slots.at(output.name));
}

void FunctionLowering::emitInstruction(uint32_t row, const Instruction &step) {
    builder.SetInsertPoint(blocks.at(row));
    if (step.target == "_return") return emitReturn(row);
    auto next = blocks.at(step.successors.at(0));
    if (step.target == "_goto") {
        builder.CreateBr(next);
        return;
    }
    if (step.target == "_branch") {
        builder.CreateCondBr(builder.CreateICmpNE(loadOperand(step.reads[0], row, -1), builder.getInt64(0)), next,
                             blocks.at(step.successors[1]));
        return;
    }
    vector<Value *> arguments;
    if (step.target != "_isnullptr") {
        for (size_t i = 0; i < step.reads.size(); ++i) {
            const auto &value = step.reads[i];
            if (value.measurement == Measurement::Bytes) {
                auto argument = loadOperand(value, row, -int(i + 1));
                if (utf32Literal(value)) {
                    argument = builder.getInt64(value.characters.size());
                } else if (auto kind = value.scalarView ? value.scalarView : scalar(value.type)) {
                    argument = builder.getInt64(rwkernel_scalar_bytes(kind));
                } else {
                    auto view = builder.CreateIntToPtr(argument, builder.getPtrTy());
                    if (value.type == "[]char/utf32") {
                        argument = calls.load(calls.address(view, 1));
                    } else {
                        auto elements = builder.CreateConstGEP1_64(builder.getInt8Ty(), view, offsetof(KVLangArrayBinding, elements));
                        argument = builder.CreateMul(builder.CreateLoad(word, elements), builder.getInt64(arrayElementBytes(value.type)));
                    }
                }
                arguments.push_back(argument);
            } else if (step.function && utf32Literal(value))
                arguments.push_back(bindText(builder, textViews.at(&value),
                                             literals.address(builder, imageEnd, value.characters),
                                             builder.getInt64(value.characters.size())));
            else
                arguments.push_back(loadOperand(value, row, -int(i + 1)));
            if (value.requiredSize) {
                auto mismatch = builder.CreateICmpNE(arguments.back(), builder.getInt64(*value.requiredSize));
                failAtRow(mismatch, builder.getInt32(-EMSGSIZE), row);
            }
            if (value.measurement == Measurement::BitsToBytes)
                arguments.back() = builder.CreateLShr(builder.CreateAdd(arguments.back(), builder.getInt64(7)), 3);
        }
    }
    if (function.continuations.contains(row)) return calls.push(row, arguments);
    if (function.tail.contains(row)) return emitTailCall(row, step, arguments);
    if (step.target == "kvlang/_resolvekey") {
        const auto &name = step.writes.front().name;
        if (saved.contains(name)) {
            builder.CreateStore(arguments[1], saved.at(name));
            builder.CreateStore(builder.getInt8(RWKERNEL_INTEGER_MAP), written.at(name));
        }
    }
    if (step.utf32Access()) {
        emitTextAccess(row, step, arguments);
    } else if (step.implementation == integerMemberAddress) {
        const auto &name = step.writes.front().name;
        writeGroups[name] = arguments[0];
        builder.CreateStore(arguments[1], slots.at(name));
    } else if (step.implementation == integerMemberLookup) {
        emitMemberLookup(row, step, arguments);
    } else if (arrayRead(step.target) || step.target == "ndarray/_set") {
        emitArrayAccess(row, step, arguments);
    } else if (step.function) {
        emitCall(row, step, std::move(arguments));
    } else if (!step.changesLangtype()) {
        emitScalar(row, step, std::move(arguments));
    }
    for (auto &output : step.writes) {
        if ((!step.function || step.memberWrite) && written.contains(output.name)) {
            uint8_t marker = step.target == "ndarray/_set"
                                 ? (output.isMember() ? RWKERNEL_STRUCTURE_VIEW : RWKERNEL_WRITE_ARRAY)
                             : output.type == "[]char/utf32"           ? RWKERNEL_WRITE_TEXT
                             : step.memberWrite                        ? loopInput(output.type)
                             : function.recovery.contains(output.name) ? 1
                                                                       : scalar(output.type);
            builder.CreateStore(builder.getInt8(marker), written.at(output.name));
        }
        if (pending.contains(output.name)) builder.CreateStore(builder.getFalse(), pending.at(output.name));
    }
    builder.CreateBr(next);
}
}
