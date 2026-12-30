#pragma once

#include "compiler.hpp"

namespace v9 {
inline void requireFusion(bool valid, const string &reason) {
    if (!valid) throw Unsupported(reason);
}

bool isComparison(const string &name);
void bindScalarType(Operand &operand, const string &expected, int column = 0);
void requireCompute(const Library &library, const string &name);
Implementation readImplementation(const Library &library, Kernel &kernel, const string &name);
void bindGroupField(const Library &library, Operand &input, const Operand &group, int column);
Function foldMembers(const Library &library, Function function);
void analyzeTextAccess(const Library &library, Kernel &kernel, Instruction &step, std::map<string, string> &types);
void analyzeMapMember(const Library &library, Kernel &kernel, Instruction &step);
void analyzeOperation(const Library &library, Kernel &kernel, Instruction &step);

LeafReturn planLeaf(const Function &function, const Diagnostics &diagnostics);
void analyzeControlFlow(const Kernel &kernel, Function &function, bool region);
void validateRegionWrites(const Kernel &region);
}
