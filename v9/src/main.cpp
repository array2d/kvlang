#include "compiler.hpp"
#include <iostream>

namespace v9 {
static vector<string> cudaBody(const Kernel &kernel, const Function &function, const vector<string> &inputs,
                               string &source, unsigned &counter) {
    std::map<string, string> slots;
    for (size_t i = 0; i < inputs.size(); ++i) slots[function.inputs[i].name] = inputs[i];
    for (auto &[row, step] : function.rows) {
        vector<string> values;
        for (auto &operand : step.reads)
            values.push_back(operand.name.empty() ? to_string(operand.bits) + "ULL" : slots.at(operand.name));
        if (step.target == "_return") {
            for (auto &output : function.outputs) values.push_back(slots.at(output.name));
            return values;
        }
        if (step.function && !function.tail.contains(row)) {
            auto callee = std::ranges::find(kernel.functions, step.target, &Function::name);
            values = cudaBody(kernel, *callee, values, source, counter);
        } else if (step.target != "_copy") {
            static const std::map<string, string> tokens{{"_add", "+"}, {"_sub", "-"}, {"_mul", "*"}};
            if (!tokens.contains(step.target)) throw Unsupported("CUDA cannot lower " + step.target);
            string name = "value" + to_string(counter++);
            source += "    const Word " + name + " = " + values[0] + " " + tokens.at(step.target) + " " +
                      values[1] + ";\n";
            values = {name};
        }
        for (size_t i = 0; i < step.writes.size(); ++i) slots[step.writes[i].name] = values.at(i);
    }
    throw Unsupported("CUDA requires a return");
}

string cuda(const Kernel &kernel) {
    auto &root = kernel.functions.front();
    if (root.inputs.size() != 3 || root.outputs.size() != 1 || kernel.exit)
        throw Unsupported("CUDA requires three integer inputs and one output");
    for (auto &function : kernel.functions)
        for (auto &[row, step] : function.rows)
            for (auto &value : step.reads)
                if (value.type != "int64") throw Unsupported("CUDA requires integer operands");
    string symbol = kernel.name.substr(kernel.name.rfind('/') + 1);
    string source = "typedef unsigned long long Word;\nextern \"C\" __global__ void " + symbol +
                    "(const Word *values, Word input1, Word input2, Word *output, Word count) {\n"
                    "    const Word index = (Word)blockIdx.x * blockDim.x + threadIdx.x;\n"
                    "    if (index >= count) return;\n    const Word input0 = values[index];\n";
    unsigned counter = 0;
    auto results = cudaBody(kernel, root, {"input0", "input1", "input2"}, source, counter);
    return source + "    output[index] = " + results.at(0) + ";\n}\n";
}

static void run(const vector<string> &arguments) {
    string action;
    if (arguments.size() == 3 && (arguments[0] == "compile" || arguments[0] == "check"))
        action = arguments[0];
    else if (arguments.size() == 4 && arguments[0] == "compile" && arguments[3] == "--no-publish")
        action = "check";
    else if (arguments.size() == 4 && arguments[0] == "emit" &&
             (arguments[3] == "llvm" || arguments[3] == "cuda"))
        action = arguments[3];
    else
        throw runtime_error("usage: v9 check <connection> /lib/foo | v9 compile <connection> /lib/foo "
                            "[--no-publish] | v9 emit <connection> /lib/foo llvm|cuda");
    Library library(arguments[1]);
    auto kernels = compile(library, arguments[2]);
    if (kernels.size() != 1 && (action == "llvm" || action == "cuda"))
        throw Unsupported("cannot emit multiple loop kernels as one module");
    if (action == "cuda") {
        std::cout << cuda(kernels.front());
        return;
    }
    vector<MachineCode> results;
    for (auto &kernel : kernels) results.push_back(generate(kernel, action == "llvm"));
    if (action == "llvm") return;
    for (size_t i = 0; i < kernels.size(); ++i) {
        auto &kernel = kernels[i];
        if (action == "compile") {
            library.publish(kernel, results[i]);
            std::cout << "/rwkernel/llvm/" << kernel.name << "\n";
            continue;
        }
        auto &entry = kernel.functions.front();
        if (kernel.exit)
            std::cout << arguments[2] << ": loop entry=" << entry.entry << " exit=" << kernel.exit << "\n";
        if (!entry.range.array.empty())
            std::cout << "inplace " << entry.range.array << " (0 <= " << entry.range.begin
                      << " <= " << entry.range.end << " < " << entry.range.capacity << ")\n";
        size_t operations = 0;
        for (auto &function : kernel.functions) {
            operations += function.rows.size();
            for (auto row : function.tail)
                std::cout << "/lib/" << function.name << "/.text/[" << row
                          << ",0]: self tail call, reuse frame\n";
        }
        std::cout << arguments[2] << " -> " << kernel.name << " (reads=" << entry.inputs.size()
                  << ", writes=" << entry.outputs.size() << ", operations=" << operations << ")\n";
    }
}
}

int main(int count, char **arguments) {
    try {
        v9::run({arguments + 1, arguments + count});
        return 0;
    } catch (const std::exception &error) {
        std::cerr << "v9: " << error.what() << "\n";
        return 1;
    }
}
