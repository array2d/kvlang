#include "lowering.hpp"
#include <rwkernel_argument.h>
#include <kvlangxvalue/kvlangxvalue.h>
#include <cerrno>

namespace v9 {
Value *Continuations::frame(Value *depth) const {
    auto first = field(RWKERNEL_ARGUMENTS + function.inputs.size() + function.optional.size());
    auto offset = builder.CreateMul(depth, builder.getInt64(function.frameWords));
    return builder.CreateGEP(builder.getInt64Ty(), first, offset);
}

Value *Continuations::savedLocals(Value *record) const {
    return address(record, function.frameWords - function.localWords);
}

void Continuations::bindShape(const string &name, Value *dimensions, Value *rank) const {
    auto view = saved.at(name);
    builder.CreateStore(dimensions, address(view, offsetof(KVLangArrayBinding, data) / sizeof(uint64_t)));
    builder.CreateStore(rank, address(view, offsetof(KVLangArrayBinding, elements) / sizeof(uint64_t)));
    builder.CreateStore(builder.getInt64(1), address(view, offsetof(KVLangArrayBinding, rank) / sizeof(uint64_t)));
    builder.CreateStore(rank, address(view, offsetof(KVLangArrayBinding, dimensions) / sizeof(uint64_t)));
    builder.CreateStore(builder.CreatePtrToInt(view, builder.getInt64Ty()), slots.at(name));
}

void Continuations::saveShape(Value *view, Value *record, Value *absent) const {
    auto present = block("shape.present");
    auto copy = block("shape.axis");
    auto done = block("shape.saved");
    builder.CreateStore(builder.getInt64(0), record);
    builder.CreateCondBr(absent, done, present);
    builder.SetInsertPoint(present);
    auto rank = load(address(view, offsetof(KVLangArrayBinding, elements) / sizeof(uint64_t)));
    auto source = builder.CreateLoad(builder.getPtrTy(), view);
    builder.CreateStore(rank, record);
    builder.CreateBr(copy);
    builder.SetInsertPoint(copy);
    auto word = builder.getInt64Ty();
    auto axis = builder.CreatePHI(word, 2);
    axis->addIncoming(builder.getInt64(0), present);
    auto next = builder.CreateAdd(axis, builder.getInt64(1));
    builder.CreateStore(load(builder.CreateGEP(word, source, axis)), builder.CreateGEP(word, record, next));
    axis->addIncoming(next, copy);
    builder.CreateCondBr(builder.CreateICmpULT(next, rank), copy, done);
    builder.SetInsertPoint(done);
}

void Continuations::spill(Value *record, bool reset) const {
    size_t index = 0;
    for (auto &[name, coordinate] : function.frameLocals) {
        auto state = builder.CreateLoad(builder.getInt8Ty(), written.at(name));
        auto absent = builder.CreateICmpEQ(state, builder.getInt8(RWKERNEL_UNINITIALIZED));
        if (uint8_t(coordinate) == RWKERNEL_READ_ARRAY) {
            builder.CreateStore(builder.getInt64(coordinate), address(record, index));
            saveShape(saved.at(name), address(record, index + 1), absent);
            index += 2 + KVLANG_XVALUE_COMPACT_MAX_AXES;
        } else if (uint8_t(coordinate) == RWKERNEL_UTF32_VIEW) {
            auto view = saved.at(name);
            auto data = builder.CreateSelect(absent, builder.getInt64(0), load(view));
            builder.CreateStore(builder.getInt64(coordinate), address(record, index));
            builder.CreateStore(data, address(record, index + 1));
            builder.CreateStore(builder.CreateSelect(absent, builder.getInt64(0), load(address(view, 1))),
                                address(record, index + 2));
            index += 4;
        } else {
            Value *position = builder.getInt64(coordinate);
            if (auto local = function.localTypeCoordinates.find(name); local != function.localTypeCoordinates.end()) {
                for (auto [type, slot] : local->second) {
                    if (slot == coordinate) continue;
                    auto active = builder.CreateICmpEQ(state, builder.getInt8(type));
                    position = builder.CreateSelect(active, builder.getInt64(slot), position);
                }
            }
            auto key = builder.CreateSelect(absent, builder.getInt64(0), position);
            auto value = builder.CreateSelect(absent, builder.getInt64(0), load(saved.at(name)));
            builder.CreateStore(key, address(record, index++));
            builder.CreateStore(value, address(record, index++));
        }
        if (reset) builder.CreateStore(builder.getInt8(RWKERNEL_UNINITIALIZED), written.at(name));
    }
}

void Continuations::restore(Value *record) const {
    size_t index = 0;
    for (auto &[name, coordinate] : function.frameLocals) {
        auto key = load(address(record, index++));
        auto value = load(address(record, index++));
        bool shape = uint8_t(coordinate) == RWKERNEL_READ_ARRAY;
        auto absent = builder.CreateICmpEQ(shape ? value : key, builder.getInt64(0));
        auto tag = builder.CreateSelect(absent, builder.getInt8(RWKERNEL_UNINITIALIZED), builder.CreateTrunc(key, builder.getInt8Ty()));
        builder.CreateStore(tag, written.at(name));
        if (shape) {
            bindShape(name, address(record, index), value);
            index += KVLANG_XVALUE_COMPACT_MAX_AXES;
        } else
            builder.CreateStore(value, saved.at(name));
    }
}

void Continuations::capture(Value *depth, Value *row, bool complete, BasicBlock *next) const {
    auto trace = body->getArg(body->arg_size() - 2);
    auto save = block("capture");
    auto write = block("capture.locals");
    builder.CreateCondBr(builder.CreateIsNull(trace), next, save);
    builder.SetInsertPoint(save);
    auto pointer = builder.getPtrTy();
    auto index = builder.getInt32Ty();
    auto callback =
        body->getParent()->getOrInsertFunction("kvlang.failure.frame", pointer, pointer, index, index, index, index);
    auto values = builder.CreateCall(
        callback, {trace, depth, row, builder.getInt32(function.localWords / 2), builder.getInt32(complete)});
    builder.CreateCondBr(builder.CreateIsNull(values), next, write);
    builder.SetInsertPoint(write);
    spill(values, false);
    builder.CreateBr(next);
}

void Continuations::returnValue(const Operand &output, Value *result) const {
    if (output.name == "_") return;
    builder.CreateStore(result, slots.at(output.name));
    if (written.contains(output.name)) builder.CreateStore(builder.getInt8(scalar(output.type)), written.at(output.name));
}

void Continuations::enter() const {
    auto depth = load(field(RWKERNEL_DEPTH));
    rejectIf(builder, builder.CreateICmpUGE(depth, load(field(RWKERNEL_DEPTH_LIMIT))), builder.getInt32(-EOVERFLOW));
    auto fresh = builder.CreateICmpEQ(depth, builder.getInt64(0));
    for (size_t i = 0; i < function.inputs.size(); ++i) {
        Value *value = body->getArg(1 + i);
        if (!readView(function.inputs[i].type))
            value = builder.CreateSelect(fresh, value, load(field(RWKERNEL_ARGUMENTS + i)));
        builder.CreateStore(value, slots.at(function.inputs[i].name));
    }
}

void Continuations::bindInputs(const Instruction &call, const vector<Value *> &arguments) const {
    for (size_t i = 0; i < arguments.size(); ++i) {
        const auto &name = function.inputs[i].name;
        builder.CreateStore(arguments[i], slots.at(name));
        if (function.optional.contains(name))
            builder.CreateStore(builder.getInt64(call.reads[i].name == "_"), slots.at(name.substr(1)));
    }
}

void Continuations::inlineLeaf(uint32_t row, const vector<Value *> &arguments) const {
    std::map<string, Value *> values;
    for (size_t i = 0; i < arguments.size(); ++i) values[function.inputs[i].name] = arguments[i];
    auto read = [&](const Operand &input) -> Value * {
        return input.name.empty() ? builder.getInt64(input.bits) : values.at(input.name);
    };
    auto emit = [&](const vector<uint32_t> &path) {
        for (auto number : path) {
            auto &step = function.rows.at(number);
            vector<Value *> operands;
            for (auto &operand : step.reads) operands.push_back(read(operand));
            values[step.writes.front().name] = computeScalar(builder, *body->getParent(), step, std::move(operands));
        }
    };
    const auto &leaf = function.leaf;
    emit(leaf.guard);
    auto test = read(function.rows.at(leaf.branch).reads.front());
    auto direct = builder.CreateICmpEQ(test, builder.getInt64(leaf.first));
    auto active = builder.CreateICmpNE(load(field(RWKERNEL_SUSPEND)), builder.getInt64(1));
    auto terminal = block("leaf");
    auto recurse = block("recurse");
    builder.CreateCondBr(builder.CreateAnd(direct, active), terminal, recurse);
    builder.SetInsertPoint(terminal);
    emit(leaf.result);
    auto &step = function.rows.at(row);
    returnValue(step.writes.front(), values.at(function.outputs.front().name));
    builder.CreateBr(blocks.at(step.successors.front()));
    builder.SetInsertPoint(recurse);
}

void Continuations::push(uint32_t row, const vector<Value *> &arguments) const {
    auto depth = load(field(RWKERNEL_DEPTH));
    auto next = builder.CreateAdd(depth, builder.getInt64(1));
    rejectIf(builder, builder.CreateICmpUGE(next, load(field(RWKERNEL_DEPTH_LIMIT))), builder.getInt32(-EOVERFLOW));
    if (function.leaf.branch) inlineLeaf(row, arguments);
    auto record = frame(depth);
    builder.CreateStore(builder.getInt64(row), record);
    size_t index = 1;
    for (auto &name : function.continuations.at(row)) builder.CreateStore(load(slots.at(name)), address(record, index++));
    spill(savedLocals(record), true);
    builder.CreateStore(next, field(RWKERNEL_DEPTH));
    auto &step = function.rows.at(row);
    bindInputs(step, arguments);
    auto &output = function.outputs.front().name;
    if (function.optional.contains(output))
        builder.CreateStore(builder.getInt64(step.writes.front().name == "_"), slots.at(output.substr(1)));
    auto pause = block("suspend");
    auto stop = load(field(RWKERNEL_SUSPEND));
    auto full = builder.CreateAnd(builder.CreateICmpNE(stop, builder.getInt64(0)), builder.CreateICmpUGE(next, stop));
    builder.CreateCondBr(full, pause, blocks.at(function.entry));
    builder.SetInsertPoint(pause);
    for (size_t i = 0; i < arguments.size(); ++i)
        builder.CreateStore(readView(function.inputs[i].type) ? builder.getInt64(0) : arguments[i],
                            field(RWKERNEL_ARGUMENTS + i));
    builder.CreateRet(builder.getInt32(RWKERNEL_SUSPENDED));
}

void Continuations::pop() const {
    auto &output = function.outputs.front();
    auto result = load(slots.at(output.name));
    auto depth = load(field(RWKERNEL_DEPTH));
    auto finish = block("finish");
    auto resume = block("resume");
    builder.CreateCondBr(builder.CreateICmpEQ(depth, builder.getInt64(0)), finish, resume);
    builder.SetInsertPoint(finish);
    if (function.optional.contains(output.name)) {
        auto skip = block("unbound");
        auto commit = block("write");
        builder.CreateCondBr(builder.CreateICmpNE(load(slots.at(output.name.substr(1))), builder.getInt64(0)), skip,
                             commit);
        builder.SetInsertPoint(skip);
        builder.CreateRet(builder.getInt32(0));
        builder.SetInsertPoint(commit);
    }
    builder.CreateStore(result, body->getArg(1 + function.inputs.size()));
    builder.CreateStore(builder.getInt8(scalar(output.type)), body->getArg(2 + function.inputs.size()));
    builder.CreateRet(builder.getInt32(0));
    builder.SetInsertPoint(resume);
    auto previous = builder.CreateSub(depth, builder.getInt64(1));
    auto record = frame(previous);
    builder.CreateStore(previous, field(RWKERNEL_DEPTH));
    restore(savedLocals(record));
    auto invalid = block("invalid.row");
    auto dispatch = builder.CreateSwitch(load(record), invalid, function.continuations.size());
    builder.SetInsertPoint(invalid);
    builder.CreateRet(builder.getInt32(-EBADMSG));
    for (auto &[row, live] : function.continuations) {
        auto &step = function.rows.at(row);
        auto restore = block("return.to.caller");
        dispatch->addCase(builder.getInt64(row), restore);
        builder.SetInsertPoint(restore);
        size_t index = 1;
        for (auto &name : live) builder.CreateStore(load(address(record, index++)), slots.at(name));
        returnValue(step.writes.front(), result);
        builder.CreateBr(blocks.at(step.successors.front()));
    }
}
}
