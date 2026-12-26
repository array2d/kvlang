#include "compiler.hpp"
#include <iostream>
#include <llvm/Support/JSON.h>
#include <llvm/Support/raw_ostream.h>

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

void Diagnostics::report(string level, const string &code, const string &location, const string &message) {
    if (level == "warning") {
        if (disabled.contains(code)) return;
        if (warningsAsErrors || promoted.contains(code)) level = "error";
    }
    failed |= level == "error";
    auto offset = location.find("/.text/[");
    auto position = offset == string::npos ? sourceLocations.end()
        : sourceLocations.find(location.substr(0, location.rfind(',') + 1) + "0]");
    if (json) {
        llvm::json::Object item{{"level", level}, {"code", code}, {"location", location}, {"message", message}};
        if (position != sourceLocations.end()) item["source"] = position->second;
        auto owner = location.substr(0, location.find("/."));
        if (times.contains(owner)) item["ctime"] = to_string(times.at(owner));
        llvm::errs() << llvm::json::Value(std::move(item)) << "\n";
    } else {
        if (position != sourceLocations.end()) std::cerr << position->second << ": ";
        std::cerr << location << ": " << level << ": " << message << " [" << code << "]\n";
    }
}

void Diagnostics::explain(const Failure &error, const string &fallback, bool partial) {
    if (partial && disabled.contains("-Wpartial-fusion")) return;
    report(partial ? "warning" : "error", partial ? "-Wpartial-fusion" : error.code,
           error.location.empty() ? fallback : error.location,
           (partial ? "partial fusion only. Whole function rejected: " : "") + string(error.what()));
    for (auto &note : error.notes)
        report("note", error.code, note.location, note.message);
}

static void run(vector<string> arguments, Diagnostics &diagnostics) {
    diagnostics.json = std::ranges::find(arguments, "-fdiagnostics-format=json") != arguments.end();
    std::erase_if(arguments, [&](const string &option) {
        if (option == "-fdiagnostics-format=json") return true;
        if (option == "-Rpass=fusion") diagnostics.passed = true;
        else if (option == "-Rpass-missed=fusion") diagnostics.missed = true;
        else if (option == "-Werror") diagnostics.warningsAsErrors = true;
        else if (option.starts_with("-W")) {
            bool disable = option.starts_with("-Wno-");
            bool promote = option.starts_with("-Werror=");
            auto code = "-W" + option.substr(disable ? 5 : promote ? 8 : 2);
            if (code != "-Wpartial-fusion" && code != "-Wunanchored-key" && code != "-Wdivision-by-zero")
                throw Failure("unknown warning option " + option, "invalid-option", "v9");
            diagnostics.disabled.erase(code);
            if (disable) diagnostics.disabled.insert(code);
            if (promote) diagnostics.promoted.insert(code);
        } else if (option.starts_with("-R") || option.starts_with("-fdiagnostics-"))
            throw Failure("unknown option " + option, "invalid-option", "v9");
        else return false;
        return true;
    });
    string action;
    if (arguments.size() == 3 && (arguments[0] == "compile" || arguments[0] == "check"))
        action = arguments[0];
    else if (arguments.size() == 4 && arguments[0] == "compile" && arguments[3] == "--no-publish")
        action = "check";
    else if (arguments.size() == 5 && arguments[0] == "emit" && arguments[3] == "llvm" &&
             arguments[4].starts_with("--region="))
        action = "llvm";
    else if (arguments.size() == 4 && arguments[0] == "emit" &&
             (arguments[3] == "llvm" || arguments[3] == "cuda"))
        action = arguments[3];
    else
        throw runtime_error("usage: v9 check <connection> /lib/foo | v9 compile <connection> /lib/foo "
                            "[--no-publish] | v9 emit <connection> /lib/foo llvm [--region=<entry-row>]|cuda");
    Library library(arguments[1], diagnostics);
    diagnostics.missed |= action == "check";
    diagnostics.passed |= diagnostics.json && action == "check";
    auto kernels = compile(library, arguments[2], diagnostics);
    if (diagnostics.failed) return;
    if (arguments.size() == 5) {
        auto row = arguments[4].substr(9);
        std::erase_if(kernels, [&](const Kernel &kernel) {
            return !kernel.exit || to_string(kernel.functions.front().entry) != row;
        });
        if (kernels.empty()) throw Failure("no region at row " + row, "invalid-region", arguments[2]);
    }
    if (kernels.size() != 1 && action == "llvm")
        throw Unsupported("multiple regions. Select one with --region=<entry-row>");
    if (action == "cuda") {
        if (kernels.front().standalone()) throw Unsupported("C kernels require the CPU backend");
        std::cout << cuda(kernels.front());
        return;
    }
    vector<MachineCode> results;
    for (auto &kernel : kernels) {
        results.push_back(generate(kernel, action == "llvm", diagnostics));
        if (diagnostics.passed && kernel.standalone())
            diagnostics.report("remark", "-Rpass=fusion", arguments[2] + ".src", "compiled C kernel " + kernel.name);
        if (diagnostics.passed) {
            for (auto &function : kernel.functions)
                diagnostics.report("remark", "-Rpass=fusion", instructionKey(function.name, function.entry),
                                   "fused into " + kernel.name + " (" +
                                       to_string(function.rows.size() - (kernel.exit && &function == &kernel.functions.front())) +
                                       " original rows)");
        }
    }
    if (diagnostics.failed) return;
    if (action == "llvm") return;
    for (size_t i = 0; i < kernels.size(); ++i) {
        auto &kernel = kernels[i];
        if (action == "compile") {
            library.publish(kernel, results[i]);
            std::cout << "/rwkernel/llvm/" << kernel.name << "\n";
            continue;
        }
        if (kernel.standalone()) {
            auto &entry = kernel.implementations.front();
            std::cout << arguments[2] << " -> " << kernel.name << " (C, reads=" << entry.inputs.size()
                      << ", writes=1)\n";
            continue;
        }
        auto &entry = kernel.functions.front();
        if (kernel.exit)
            std::cout << arguments[2] << ": region entry=" << entry.entry << " exit=" << kernel.exit << "\n";
        if (!entry.range.array.empty())
            std::cout << "inplace " << entry.range.array << " (0 <= " << entry.range.begin
                      << " <= " << entry.range.end << " < " << entry.range.capacity << ")\n";
        size_t operations = 0;
        for (auto &function : kernel.functions) {
            operations += function.rows.size() - (kernel.exit && &function == &kernel.functions.front());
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
    v9::Diagnostics diagnostics;
    std::string location = "v9";
    for (int index = 1; index < count; ++index) {
        std::string option = arguments[index];
        if (option.starts_with("/lib/")) location = option;
    }
    try {
        v9::run({arguments + 1, arguments + count}, diagnostics);
    } catch (const v9::Failure &error) {
        diagnostics.explain(error, location);
    } catch (const std::exception &error) {
        diagnostics.report("error", "v9", location, error.what());
    }
    return diagnostics.failed ? 1 : 0;
}
