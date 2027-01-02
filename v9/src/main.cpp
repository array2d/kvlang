#include "compiler.hpp"
#include <charconv>
#include <iostream>

namespace v9 {
static void display(const vector<Kernel> &kernels, const string &path, Action action) {
    for (const auto &kernel : kernels) {
        if (action == Action::Publish) {
            std::cout << kernel.artifact() << "\n";
            continue;
        }
        if (kernel.standalone()) {
            auto &entry = kernel.implementations.front();
            std::cout << path << " -> " << kernel.name << " (C, reads=" << entry.inputs.size()
                      << ", writes=1)\n";
            continue;
        }
        auto &entry = kernel.functions.front();
        if (kernel.region()) {
            std::cout << path << ": region entry=" << entry.entry << " exit=";
            for (auto row : kernel.exits)
                std::cout << (row == *kernel.exits.begin() ? "" : ",") << row;
            std::cout << "\n";
            for (auto &name : entry.outputsNeedingInitialValues)
                std::cout << "read-write " << name << "\n";
        }
        if (!entry.recovery.empty())
            std::cout << "recovery locals=" << entry.recovery.size() << "\n";
        size_t operations = 0;
        for (auto &function : kernel.functions) {
            operations += kernel.originalRows(function);
            for (auto &[row, live] : function.continuations) {
                std::cout << instructionKey(function.name, row) << ": retain frame in KVSpace, resume row "
                          << function.rows.at(row).successors.front() << ", live";
                for (auto &name : live) std::cout << " " << name;
                std::cout << " (" << function.frameWords << " words per frame)\n";
            }
            for (auto row : function.tail)
                std::cout << "/lib/" << function.name << "/.text/[" << row
                          << ",0]: self tail call, reuse frame\n";
        }
        std::cout << path << " -> " << kernel.name << " (reads=" << entry.inputs.size()
                  << ", writes=" << entry.outputCount() << ", operations=" << operations << ")\n";
    }
}

static void run(vector<string> arguments, Diagnostics &diagnostics) {
    diagnostics.json = std::ranges::find(arguments, "-fdiagnostics-format=json") != arguments.end();
    bool functionsOnly = false;
    uint32_t requestedHeader = 0;
    std::erase_if(arguments, [&](const string &option) {
        if (option == "-fdiagnostics-format=json") return true;
        constexpr std::string_view budget = "--recursive-inline-budget=";
        if (option.starts_with(budget)) {
            const char *end = option.data() + option.size();
            unsigned amount;
            auto parsed = std::from_chars(option.data() + budget.size(), end, amount);
            if (diagnostics.recursiveBudget || parsed.ptr != end || parsed.ec != std::errc())
                throw Failure("expected one nonnegative recursive inline budget", "invalid-option", "v9");
            diagnostics.recursiveBudget = amount;
            return true;
        }
        if (option.starts_with("--loop=")) {
            auto end = option.data() + option.size();
            if (requestedHeader) throw Failure("duplicate loop selector", "invalid-option", "v9");
            auto parsed = std::from_chars(option.data() + 7, end, requestedHeader);
            if (parsed.ptr != end || parsed.ec != std::errc() || !requestedHeader)
                throw Failure("expected one positive loop row", "invalid-option", "v9");
            return true;
        }
        if (option == "--rwfunc-only") functionsOnly = true;
        else if (option == "--statistics") diagnostics.statistics = true;
        else if (option == "-Rpass=fusion") diagnostics.passed = true;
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
    Action action;
    if (arguments.size() == 3 && (arguments[0] == "compile" || arguments[0] == "check"))
        action = arguments[0] == "compile" ? Action::Publish : Action::Check;
    else if (arguments.size() == 4 && arguments[0] == "compile" && arguments[3] == "--no-publish")
        action = Action::Check;
    else if ((arguments.size() == 4 || (arguments.size() == 5 && arguments[4].starts_with("--region="))) &&
             arguments[0] == "emit" && arguments[3] == "llvm")
        action = Action::EmitLLVM;
    else
        throw runtime_error("usage: v9 check <connection> /lib/foo | v9 compile <connection> /lib/foo "
                            "[--loop=<row> | --rwfunc-only] [--recursive-inline-budget=<operations>] [--no-publish] [--statistics] | v9 emit <connection> /lib/foo llvm [--region=<entry-row>]");
    void *space;
    std::unique_ptr<LayoutLibrary, decltype(&kvlangLayoutCloseLibrary)> source(
        kvlangLayoutOpenLibrary(arguments[1].c_str(), &space), kvlangLayoutCloseLibrary);
    if (!source) throw runtime_error("KVSpace connection failed");
    Library library(source.get(), diagnostics);
    std::optional<string> selected;
    if (arguments.size() == 5) selected = arguments[4].substr(9);
    diagnostics.missed |= action == Action::Check;
    diagnostics.passed |= diagnostics.json && action == Action::Check;
    diagnostics.passed |= diagnostics.statistics;
    bool directory = arguments[2].ends_with('/');
    if (requestedHeader && (directory || action == Action::EmitLLVM))
        throw Failure("--loop requires check or compile of one rwfunc", "invalid-option", arguments[2]);
    if (directory && action == Action::EmitLLVM)
        throw Failure("emit requires a single function", "invalid-option", arguments[2]);
    if (functionsOnly && !directory)
        throw Failure("--rwfunc-only requires a library directory", "invalid-option", arguments[2]);
    auto targets = directory ? library.targets(arguments[2], functionsOnly) : vector<string>{arguments[2]};
    bool failed = false;
    for (auto &path : targets) {
        diagnostics.failed = false;
        try {
            auto leaf = path.substr(path.rfind('/') + 1);
            if (leaf.starts_with('_')) {
                auto target = library.implementationTarget(path.substr(5));
                if (!target.empty()) {
                    diagnostics.times[path] = library.ctime(library.implementation(path.substr(5)));
                    if (directory && target != "compute") {
                        ++diagnostics.outcomes[target];
                        if (diagnostics.missed)
                            diagnostics.report("remark", "runtime-dispatch", path, target + " execution");
                        continue;
                    }
                }
            }
            display(compileTarget(library, path, action, diagnostics, requestedHeader, selected), path, action);
        } catch (const Unsupported &error) {
            ++diagnostics.outcomes[requestedHeader ? "loop-blocked" : "blocked"];
            diagnostics.explain(error, path, directory || requestedHeader ? Explanation::Blocked : Explanation::Error);
            failed |= diagnostics.failed;
            continue;
        } catch (const Failure &error) {
            diagnostics.explain(error, path);
        } catch (const std::exception &error) {
            diagnostics.report("error", "v9", path, error.what());
        }
        if (diagnostics.failed) ++diagnostics.outcomes["errors"];
        failed |= diagnostics.failed;
    }
    diagnostics.failed = failed;
    diagnostics.summary();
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
    if (diagnostics.failed) return 1;
    return diagnostics.outcomes.contains("loop-blocked") ? 3 : 0;
}
