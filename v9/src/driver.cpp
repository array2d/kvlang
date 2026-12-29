#include "compiler.hpp"
#include <cerrno>
#include <iostream>
#include <llvm/Support/JSON.h>
#include <llvm/Support/raw_ostream.h>

namespace v9 {
void Diagnostics::report(string level, const string &code, const string &location, const string &message) {
    if (level == "warning") {
        warned = true;
        if (disabled.contains(code)) return;
        if (warningsAsErrors || promoted.contains(code)) level = "error";
    }
    failed |= level == "error";
    if (statistics) ++counts[{location, code, message}];
    if (client) {
        if (client->diagnostic) client->diagnostic(client->context, level.c_str(), code.c_str(), location.c_str(), message.c_str());
        return;
    }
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

void Diagnostics::explain(const Failure &error, const string &fallback, Explanation reason) {
    const auto &location = error.location.empty() ? fallback : error.location;
    if (reason == Explanation::PartialFusion) {
        if (disabled.contains("-Wpartial-fusion")) return;
        report("warning", "-Wpartial-fusion", location, "partial fusion only. Whole function rejected: " + string(error.what()));
    } else {
        report(reason == Explanation::Blocked ? "remark" : "error", error.code, location, error.what());
    }
    for (auto &note : error.notes)
        report("note", error.code, note.location, note.message);
}

void Diagnostics::summary() const {
    if (!statistics) return;
    for (auto &[key, count] : counts) {
        auto &[location, code, message] = key;
        auto owner = location.substr(0, location.find("/."));
        auto time = times.contains(owner) ? to_string(times.at(owner)) : "";
        if (json)
            llvm::errs() << llvm::json::Value(llvm::json::Object{
                {"level", "statistic"}, {"location", location}, {"ctime", time},
                {"code", code}, {"count", count}, {"message", message}}) << "\n";
        else
            std::cerr << count << "x " << location << " " << time << " [" << code << "] " << message << "\n";
    }
    if (json) {
        llvm::json::Object totals{{"level", "summary"}};
        for (auto &[outcome, count] : outcomes) totals[outcome] = count;
        llvm::errs() << llvm::json::Value(std::move(totals)) << "\n";
    } else {
        for (auto &[outcome, count] : outcomes) std::cerr << outcome << "=" << count << " ";
        std::cerr << "\n";
    }
}

vector<Kernel> compileTarget(const Library &library, const string &path, Action action,
                             Diagnostics &diagnostics, uint32_t requestedHeader, const std::optional<string> &selected) {
    auto kernels = compile(library, path, diagnostics, requestedHeader);
    if (diagnostics.failed) return {};
    if (selected) {
        const auto &row = *selected;
        std::erase_if(kernels, [&](const Kernel &kernel) {
            return !kernel.region() || to_string(kernel.functions.front().entry) != row;
        });
        if (kernels.empty()) throw Failure("no region at row " + row, "invalid-region", path);
    }
    if (kernels.size() != 1 && action == Action::EmitLLVM)
        throw Unsupported("multiple regions. Select one with --region=<entry-row>");
    vector<std::optional<MachineCode>> results;
    for (auto &kernel : kernels) {
        if (action == Action::Publish && library.reusable(kernel)) {
            results.emplace_back();
            ++diagnostics.outcomes["reused"];
            if (diagnostics.passed)
                diagnostics.report("remark", "-Rpass=fusion", path, "reused " + kernel.artifact());
            continue;
        }
        diagnostics.warned = false;
        auto &result = results.emplace_back(generate(kernel, action == Action::EmitLLVM, diagnostics));
        result->cacheable = !diagnostics.warned;
        if (diagnostics.passed && kernel.standalone())
            diagnostics.report("remark", "-Rpass=fusion", kernel.implementations.front().source.main, "compiled C kernel " + kernel.name);
        if (diagnostics.passed) {
            for (auto &function : kernel.functions)
                diagnostics.report("remark", "-Rpass=fusion", instructionKey(function.name, function.entry),
                                   "fused into " + kernel.name + " (" +
                                       to_string(kernel.originalRows(function)) +
                                       " original rows)");
        }
    }
    if (diagnostics.failed || action == Action::EmitLLVM) return {};
    if (action == Action::Publish) {
        for (size_t i = 0; i < kernels.size(); ++i) {
            if (results[i]) library.publish(kernels[i], *results[i]);
        }
    }
    ++diagnostics.outcomes[kernels.front().standalone() ? "compute" : kernels.front().region() ? "partial" : "whole"];
    return kernels;
}
}

extern "C" int kvlangV9Compile(const KVLangV9Compiler *compiler, const char *path, uint32_t loop, int64_t expected_ctime) {
    if (!compiler || !compiler->library || !path) return -EINVAL;
    v9::Diagnostics diagnostics;
    diagnostics.client = compiler;
    try {
        v9::Library library(compiler->library, diagnostics);
        std::string target(path);
        if (!target.starts_with("/lib/") || target.ends_with('/'))
            throw v9::Failure("expected a single /lib/ function", "invalid-option", target);
        if (expected_ctime) {
            auto name = target.substr(5);
            if (name[name.rfind('/') + 1] == '_') name = library.implementation(name);
            if (library.ctime(name) != expected_ctime)
                throw v9::Failure("function changed before compilation", "stale-entry", target);
        }
        auto kernels = v9::compileTarget(library, target, v9::Action::Publish, diagnostics, loop);
        if (diagnostics.failed) return -EINVAL;
        if (compiler->artifact)
            for (const auto &kernel : kernels) compiler->artifact(compiler->context, kernel.artifact().c_str());
        return 0;
    } catch (const v9::Unsupported &error) {
        diagnostics.explain(error, path, v9::Explanation::Blocked);
        return -ENOTSUP;
    } catch (const v9::Failure &error) {
        diagnostics.explain(error, path);
        return error.code == "stale-entry" ? -ESTALE : -EINVAL;
    } catch (const std::exception &error) {
        diagnostics.report("error", "v9", path, error.what());
        return -EIO;
    }
}
