#include "lowering.hpp"
#include <rwkernel_argument.h>
#include <cerrno>
#include <cstdio>
#include <dlfcn.h>
#include <filesystem>
#include <clang/Basic/Version.h>
#include <clang/CodeGen/CodeGenAction.h>
#include <clang/Frontend/TextDiagnosticPrinter.h>
#include <clang/Tooling/Tooling.h>
#include <llvm/IR/DebugInfo.h>
#include <llvm/IR/InstIterator.h>
#include <llvm/Linker/Linker.h>
#include <llvm/Support/JSON.h>
#include <llvm/Support/VirtualFileSystem.h>

namespace v9 {
class GenerateModule final : public clang::EmitLLVMOnlyAction {
    std::unique_ptr<Module> &result;

    void EndSourceFileAction() override {
        clang::EmitLLVMOnlyAction::EndSourceFileAction();
        result = takeModule();
    }

  public:
    GenerateModule(llvm::LLVMContext &context, std::unique_ptr<Module> &output)
        : clang::EmitLLVMOnlyAction(&context), result(output) {}
};

static std::filesystem::path systemHeaders() {
#ifdef __APPLE__
    FILE *command = popen("/usr/bin/xcrun --sdk macosx --show-sdk-path", "r");
    if (!command) throw runtime_error("cannot start xcrun");
    char path[PATH_MAX];
    bool found = fgets(path, sizeof(path), command);
    if (pclose(command) != 0 || !found || path[0] != '/') throw runtime_error("cannot locate the macOS SDK with xcrun");
    return std::filesystem::path(llvm::StringRef(path).rtrim().str()) / "usr/include";
#else
    return "/usr/include";
#endif
}

static llvm::IntrusiveRefCntPtr<llvm::vfs::FileSystem> compilerHeaders() {
    Dl_info library;
    if (!dladdr(reinterpret_cast<void *>(&clang::getClangFullVersion), &library))
        throw runtime_error("cannot locate libclang-cpp");
    auto compiler =
        (std::filesystem::canonical(library.dli_fname).parent_path() / CLANG_HEADERS_RELATIVE).lexically_normal();
    auto system = systemHeaders();
    for (const auto &directory : {compiler, system})
        if (!std::filesystem::is_regular_file(directory / "stdint.h"))
            throw runtime_error("missing C headers in " + directory.string());
    auto directory = [](const char *name, const std::filesystem::path &path) {
        return llvm::json::Object{{"type", "directory-remap"}, {"name", name}, {"external-contents", path.string()}};
    };
    string mapping;
    llvm::raw_string_ostream(mapping) << llvm::json::Value(
        llvm::json::Object{{"version", 0},
                           {"use-external-names", false},
                           {"redirecting-with", "redirect-only"},
                           {"roots", llvm::json::Array{directory("/compiler", compiler), directory("/system", system)}}});
    using Redirect = llvm::vfs::RedirectingFileSystem;
    auto files =
        Redirect::create(llvm::MemoryBuffer::getMemBuffer(mapping), nullptr, "", nullptr, llvm::vfs::getRealFileSystem());
    if (!files) throw runtime_error("invalid Clang header directories");
    return files.release();
}

static std::unique_ptr<Module> clangSource(llvm::LLVMContext &context, const Implementation &entry, const string &source,
                                           const string &key, Diagnostics &diagnostics) {
    static auto headers = compilerHeaders();
    auto files = llvm::makeIntrusiveRefCnt<llvm::vfs::OverlayFileSystem>(headers);
    auto tree = llvm::makeIntrusiveRefCnt<llvm::vfs::InMemoryFileSystem>();
    for (auto &[path, bytes] : entry.source.files)
        tree->addFile(path, 0, llvm::MemoryBuffer::getMemBuffer(path == key ? source : bytes));
    auto root = key.substr(0, key.rfind('/') + 1);
    if (entry.source.files.contains(root + "rwkernel_argument.h"))
        tree->addHardLink(root + "../rwkernel_argument.h", root + "rwkernel_argument.h");
    files->pushOverlay(tree);
    clang::FileSystemOptions locations;
    auto manager = llvm::makeIntrusiveRefCnt<clang::FileManager>(locations, files);
    std::unique_ptr<Module> result;
    clang::tooling::ToolInvocation compiler({"clang", "-x", "c", "-std=c11", "-O3", "-gline-tables-only", "-fno-math-errno",
                                             "-nostdinc", "--no-default-config", "-isystem", "/compiler", "-isystem",
                                             "/system/" SYSTEM_ARCHITECTURE, "-isystem", "/system",
                                             "-fno-caret-diagnostics", "-fsyntax-only", key},
                                            std::make_unique<GenerateModule>(context, result), manager.get());
    string message;
    llvm::raw_string_ostream stream(message);
    clang::DiagnosticOptions options;
    options.ShowPresumedLoc = true;
    clang::TextDiagnosticPrinter printer(stream, options);
    compiler.setDiagnosticConsumer(&printer);
    if (!compiler.run() || !result) throw Failure(message.empty() ? "clang failed" : message, "clang", key);
    if (!message.empty()) diagnostics.report("warning", "clang", key, message);
    return result;
}

static void checkAnchors(llvm::Function &function, const string &source, Diagnostics &diagnostics) {
    std::set<llvm::Function *> visited;
    bool resolvesKey = false;
    vector<llvm::Function *> pending{&function};
    while (!pending.empty()) {
        auto current = pending.back();
        pending.pop_back();
        if (!visited.insert(current).second) continue;
        for (auto &instruction : llvm::instructions(current)) {
            auto call = llvm::dyn_cast<llvm::CallBase>(&instruction);
            if (!call) continue;
            auto callee = call->getCalledFunction();
            if (!callee) continue;
            if (!callee->isDeclaration()) pending.push_back(callee);
            if (callee->getName() != "kvspaceResolveOffset" || call->arg_size() != 6) continue;
            resolvesKey = true;
            if (!llvm::isa<llvm::ConstantPointerNull>(call->getArgOperand(3))) continue;
            auto location = call->getDebugLoc();
            diagnostics.report("warning", "-Wunanchored-key",
                               location ? source + ":" + to_string(location.getLine()) + ":" + to_string(location.getCol())
                                        : source,
                               "kvspaceResolveOffset starts at the root. For repeated lookups use "
                               "kvspaceAnchorOf and a relative key");
        }
    }
    if (resolvesKey)
        throw Unsupported("kvspaceResolveOffset needs runtime dispatch. Pass the resolved scalar to pure computation",
                          source);
}

string mathFunctionName(const llvm::CallBase &call) {
#define MATH_ARITY(name, count) {#name, count},
    static const std::map<string, unsigned> allowed{RWKERNEL_MATH_FUNCTIONS(MATH_ARITY)};
#undef MATH_ARITY
    auto callee = call.getCalledFunction();
    if (!callee || !callee->isDeclaration() || callee->isVarArg() || !call.getType()->isDoubleTy()) return {};
    auto name = callee->getName();
    if (callee->isIntrinsic() && (!name.consume_front("llvm.") || !name.consume_back(".f64"))) return {};
    auto arity = allowed.find(name.str());
    if (arity == allowed.end() || call.arg_size() != arity->second ||
        !llvm::all_of(call.args(), [](const auto &value) { return value->getType()->isDoubleTy(); }))
        return {};
    return name.str();
}

static void checkFusion(llvm::Function &wrapper, const string &name, const string &key) {
    for (auto &instruction : llvm::instructions(wrapper)) {
        if (auto call = llvm::dyn_cast<llvm::CallBase>(&instruction)) {
            auto callee = call->getCalledFunction();
            if (!mathFunctionName(*call).empty()) continue;
            if (!callee || !callee->isIntrinsic() || !callee->doesNotAccessMemory() ||
                !callee->hasFnAttribute(llvm::Attribute::Speculatable))
                throw Unsupported("external or effectful call: " + (callee ? callee->getName().str() : name), key);
        } else if (auto binary = llvm::dyn_cast<llvm::BinaryOperator>(&instruction)) {
            using Operation = llvm::Instruction;
            switch (binary->getOpcode()) {
            case Operation::FAdd:
            case Operation::FSub:
            case Operation::FMul:
            case Operation::FDiv:
            case Operation::Add:
            case Operation::Sub:
            case Operation::Mul:
            case Operation::And:
            case Operation::Or:
            case Operation::Xor:
                break;
            case Operation::Shl:
            case Operation::LShr:
            case Operation::AShr: {
                auto shift = binary->getOperand(1);
                auto constant = llvm::dyn_cast<llvm::ConstantInt>(shift);
                auto mask = llvm::dyn_cast<llvm::BinaryOperator>(shift);
                if ((constant && constant->getValue().ult(64)) ||
                    (mask && mask->getOpcode() == Operation::And &&
                     mask->getOperand(1) == llvm::ConstantInt::get(shift->getType(), 63)))
                    break;
                throw Unsupported("unbounded shift: " + name);
            }
            default:
                throw Unsupported("unsupported integer operation: " + name);
            }
        } else if (auto cast = llvm::dyn_cast<llvm::CastInst>(&instruction)) {
            auto from = cast->getSrcTy();
            auto to = cast->getDestTy();
            if (llvm::isa<llvm::BitCastInst>(cast) &&
                ((from->isIntegerTy() && to->isFloatingPointTy()) || (from->isFloatingPointTy() && to->isIntegerTy())))
                continue;
            if (from->isIntegerTy(64) && to->isIntegerTy(32) && llvm::isa<llvm::TruncInst>(cast)) continue;
            if (!from->isIntegerTy() || !llvm::isa<llvm::SIToFPInst, llvm::ZExtInst>(cast))
                throw Unsupported("unsupported scalar conversion: " + name, key);
        } else if (!llvm::isa<llvm::ReturnInst, llvm::ICmpInst, llvm::FCmpInst, llvm::SelectInst>(instruction)) {
            throw Unsupported(string("expected pure scalar arithmetic, found ") + instruction.getOpcodeName(), key);
        }
    }
}

static string cType(const string &type) {
    if (type.contains('|')) return "RWKernelArgument";
    if (type == "float32") return "float";
    return type == "float64" ? "double" : "uint64_t";
}

llvm::Function *importImplementation(Module &module, const Implementation &entry, size_t index, Diagnostics &diagnostics,
                                     bool standalone) {
    string leaf = entry.name.substr(entry.name.rfind('/') + 1);
    if (!leaf.starts_with('_') || !std::ranges::all_of(leaf, [](unsigned char c) { return std::isalnum(c) || c == '_'; }))
        throw Unsupported("expected C kernel identifier");
    string symbol = standalone ? leaf : "implementation" + to_string(index);
    string result = entry.unionResult ? "RWKernelArgument" : cType(entry.result);
    string parameters, arguments, prototype;
    bool dynamic = entry.unionResult || std::ranges::any_of(entry.unions, [](bool value) { return value; });
    for (size_t i = 0; i < entry.inputs.size(); ++i) {
        if (i) {
            parameters += ",";
            arguments += ",";
            prototype += ",";
        }
        string type = entry.unions[i] ? "uint64_t" : cType(entry.inputs[i]);
        string slot = to_string(i);
        string name = "value" + slot;
        parameters += type + " " + name;
        prototype += entry.unions[i] ? "RWKernelArgument" : type;
        if (standalone) {
            name = "reads[" + slot + "]";
            if (type == "float") name = "__builtin_bit_cast(float,(uint32_t)" + name + ")";
            if (type == "double") name = "__builtin_bit_cast(double," + name + ")";
        }
        if (entry.unions[i]) {
            string tag = standalone ? "types[" + slot + "]" : to_string(scalar(entry.inputs[i]));
            name = "(RWKernelArgument){" + name + "," + tag + "}";
        }
        arguments += name;
    }
    bool pair = !standalone && utf32Pair(entry.name);
    if (pair) {
        result = "int64_t";
        parameters = prototype = "const uint8_t *left,uint64_t left_length,const uint8_t *right,uint64_t right_length";
        arguments = "left,left_length,right,right_length";
    }
    const auto &key = entry.source.main;
    string source = "#include <stdint.h>\n#line 1 \"" + key + "\"\n" + entry.source.files.at(key) + "\n" + result +
                    " rwkernel" + leaf + "(" + (prototype.empty() ? "void" : prototype) + ");\n";
    string call = "rwkernel" + leaf + "(" + arguments + ")";
    if (!standalone) {
        if (entry.unionResult) {
            source += "uint64_t " + symbol + "(" + parameters + ") {RWKernelArgument result=" + call +
                      ";if(result.type!=" + to_string(scalar(entry.result)) + ")__builtin_trap();return result.bits;}\n";
        } else {
            source += result + " " + symbol + "(" + parameters + ") {return " + call + ";}\n";
        }
    } else {
        if (result == "float") call = "__builtin_bit_cast(uint32_t," + call + ")";
        if (result == "double") call = "__builtin_bit_cast(uint64_t," + call + ")";
        source += "int " + symbol +
                  "(const uint64_t *reads,uint64_t *writes,uint8_t *types,void (*const *math)(void),uint64_t *state){";
        bool xvalue = entry.result == "[]bit";
        auto strings = xvalue ? 0 : argumentMask(entry.result) & (RWKERNEL_UTF8 | RWKERNEL_UTF32 | RWKERNEL_ASCII);
        if (dynamic || strings) source += "if(!types)return -" + to_string(EINVAL) + ";";
        for (size_t i = 0; i < entry.inputs.size(); ++i)
            if (entry.inputs[i] == "bool") source += "if(reads[" + to_string(i) + "]>1)return -" + to_string(EINVAL) + ";";
        if (entry.name == "_div" || entry.name == "_mod") {
            string type = entry.name == "_div" ? "int64|float32|float64" : "int64";
            if (entry.inputs != vector<string>{type, type} || entry.result != type)
                throw Unsupported("invalid division signature", key);
            string integer = entry.name == "_div" ? "types[0]==RWKERNEL_INT64 && types[1]==RWKERNEL_INT64 && " : "";
            source += "if(" + integer + "!reads[1])return -" + to_string(EDOM) + ";";
        }
        if (xvalue) {
            source += "RWKernelArgument result=" + call +
                      ";if(result.type!=types[0] || result.bits!=reads[0])return -" + to_string(EINVAL) + ";";
            call = "result.bits";
        } else if (result == "RWKernelArgument") {
            source += "RWKernelArgument result=" + call +
                      ";"
                      "if(!(result.type & " +
                      to_string(argumentMask(entry.result)) +
                      ") || (result.type & (result.type-1)) || (result.type==RWKERNEL_BOOL && result.bits>1))return -" +
                      to_string(EINVAL) + ";";
            call = "result.bits";
        } else if (entry.result == "bool" || strings) {
            source += "uint64_t result=" + call + ";";
            if (!strings) source += "if(result>1)return -" + to_string(EINVAL) + ";";
            call = "result";
        }
        if (strings) {
            string tag = entry.unionResult ? "result.type" : to_string(strings);
            string count = to_string(entry.inputs.size());
            source += "if(" + tag + "&" + to_string(strings) + "){unsigned i=0;for(;i<" + count +
                      ";++i)if(types[i]==" + tag + "&&reads[i]==" + call + ")break;if(i==" + count + ")return -" +
                      to_string(EINVAL) + ";}";
        }
        if (entry.unionResult) source += "types[" + to_string(entry.inputs.size()) + "]=result.type;";
        source += "writes[0]=" + call + ";return 0;}\n";
    }
    auto input = clangSource(module.getContext(), entry, source, key, diagnostics);
    auto wrapper = input->getFunction(symbol);
    if (!wrapper || wrapper->isDeclaration()) throw Unsupported("missing implementation of " + entry.name);
    checkAnchors(*wrapper, key, diagnostics);
    llvm::StripDebugInfo(*input);
    if (!standalone && entry.unionResult) {
        for (auto &instruction : llvm::instructions(wrapper)) {
            auto call = llvm::dyn_cast<llvm::CallBase>(&instruction);
            if (call && call->getIntrinsicID() == llvm::Intrinsic::trap)
                throw Unsupported("cannot prove result type " + entry.result + " for " + entry.name, key,
                                  "unproven-result");
        }
    }
    if (pair) {
        if (!wrapper->onlyReadsMemory()) throw Unsupported("expected read-only string computation", key);
    } else if (!standalone)
        checkFusion(*wrapper, entry.name, key);
    for (auto &function : *input)
        if (&function != wrapper && !function.isDeclaration()) function.setLinkage(llvm::GlobalValue::InternalLinkage);
    wrapper->setAttributes({});
    wrapper->addFnAttr(llvm::Attribute::AlwaysInline);
    input->setDataLayout(module.getDataLayout());
    input->setTargetTriple(module.getTargetTriple());
    if (llvm::Linker::linkModules(module, std::move(input))) throw runtime_error("LLVM linking failed");
    auto linked = module.getFunction(symbol);
    if (!standalone) linked->setLinkage(llvm::GlobalValue::InternalLinkage);
    return linked;
}
}
