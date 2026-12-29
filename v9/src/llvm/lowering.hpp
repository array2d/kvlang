#pragma once

#include "compiler.hpp"
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/Module.h>

namespace v9 {
using llvm::BasicBlock;
using llvm::Module;
using llvm::Value;
using Builder = llvm::IRBuilder<>;

struct LiteralPool {
    std::map<string, size_t> distances;
    size_t length = 0;

    Value *address(Builder &builder, Value *end, const string &bytes);
    void append(Bytes &image) const;
};

string mathFunctionName(const llvm::CallBase &call);
llvm::Function *importImplementation(Module &module, const Implementation &entry, size_t index, Diagnostics &diagnostics,
                                     bool standalone);
void rejectIf(Builder &builder, Value *condition, Value *status);
Value *computeScalar(Builder &builder, Module &module, const Instruction &step, vector<Value *> values);
string readProof(const Function &function, Coordinate location);
string writeProof(const Function &function, const string &name);
Value *bindText(Builder &builder, Value *view, Value *data, Value *bytes);
Value *bindTextValue(Builder &builder, Value *view, Value *value);

struct Continuations {
    Builder &builder;
    llvm::Function *body;
    const Function &function;
    const std::map<string, Value *> &slots, &written, &saved;
    const std::map<uint32_t, BasicBlock *> &blocks;

    BasicBlock *block(const char *name) const { return BasicBlock::Create(builder.getContext(), name, body); }
    Value *address(Value *base, size_t index) const {
        return builder.CreateConstGEP1_64(builder.getInt64Ty(), base, index);
    }
    Value *field(size_t index) const { return address(body->getArg(body->arg_size() - 1), index); }
    Value *load(Value *pointer) const { return builder.CreateLoad(builder.getInt64Ty(), pointer); }
    Value *frame(Value *depth) const;
    Value *savedLocals(Value *record) const;

    void bindShape(const string &name, Value *dimensions, Value *rank) const;
    void saveShape(Value *view, Value *record, Value *absent) const;
    void spill(Value *record, bool reset) const;
    void restore(Value *record) const;
    void capture(Value *depth, Value *row, bool complete, BasicBlock *next) const;
    void returnValue(const Operand &output, Value *result) const;
    void enter() const;
    void bindInputs(const Instruction &call, const vector<Value *> &arguments) const;
    void inlineLeaf(uint32_t row, const vector<Value *> &arguments) const;
    void push(uint32_t row, const vector<Value *> &arguments) const;
    void pop() const;
};

class FunctionLowering {
    Module &module;
    const Function &function;
    LiteralPool &literals;
    const uint32_t regionExit, sourceIndex;
    llvm::Function *body;
    Builder builder;
    llvm::IntegerType *word;
    Value *imageEnd;

    std::map<string, Value *> slots, written, unbound, pending, saved, writeGroups;
    std::map<uint32_t, BasicBlock *> blocks;
    std::map<const Operand *, std::pair<Value *, Value *>> fields;
    std::map<const Operand *, Value *> textViews;
    Continuations calls;
    Value *memberValue, *localWrite, *omitted, *depth, *traceDepth;
    BasicBlock *failure;
    llvm::PHINode *failureStatus, *failureRow;

    bool recursive() const { return function.frameWords || !function.tail.empty(); }
    uint64_t location(int32_t coordinate) const { return uint64_t(sourceIndex) << 32 | uint32_t(coordinate); }
    void allocateSlots();
    void bindInputs();
    void finish(uint32_t resume);
    void finishFailure(bool captureFrames);
    Value *logicalDepth();
    Value *missingBinding(const string &name);
    void propagate(Value *condition, Value *status, uint32_t row, uint64_t origin);
    void failAtRow(Value *condition, Value *status, uint32_t row);
    void requireBinding(const string &name, uint32_t row);
    void proveAssigned(Value *missing, const string &symbol);
    Value *loadOperand(const Operand &value, uint32_t row, int column = 0);

    void emitInstruction(uint32_t row, const Instruction &step);
    void emitReturn(uint32_t row);
    void emitTailCall(uint32_t row, const Instruction &step, const vector<Value *> &arguments);
    void emitTextAccess(uint32_t row, const Instruction &step, const vector<Value *> &arguments);
    void emitArrayAccess(uint32_t row, const Instruction &step, const vector<Value *> &arguments);
    void emitMemberLookup(uint32_t row, const Instruction &step, const vector<Value *> &arguments);
    void emitMemberWrite(uint32_t row, const Instruction &step, Value *memberResult);
    void emitCall(uint32_t row, const Instruction &step, vector<Value *> arguments);
    void emitScalar(uint32_t row, const Instruction &step, vector<Value *> arguments);

  public:
    FunctionLowering(Module &module, const Function &function, LiteralPool &literals, uint32_t regionExit,
                     uint32_t sourceIndex);
    void emit(bool captureFrames) &&;
};

llvm::Function *buildModule(Module &module, const Kernel &kernel, Diagnostics &diagnostics, LiteralPool &literals);
bool proveAssignments(Module &module, llvm::Function &entry, const Kernel &kernel);
string bindCalls(llvm::Function &entry);
}
