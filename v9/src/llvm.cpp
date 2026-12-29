#include "compiler.hpp"
#include <rwkernel_argument.h>
#include <kvspace/kvspace_xvalue.h>
#include <kvlangxvalue/key.h>
#include <kvlangxvalue/kvlangxvalue.h>
#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <dlfcn.h>
#include <filesystem>
#include <clang/Analysis/FlowSensitive/Arena.h>
#include <clang/Analysis/FlowSensitive/WatchedLiteralsSolver.h>
#include <clang/Basic/Version.h>
#include <clang/CodeGen/CodeGenAction.h>
#include <clang/Frontend/TextDiagnosticPrinter.h>
#include <clang/Tooling/Tooling.h>
#include <llvm/IR/DebugInfo.h>
#include <llvm/IR/Dominators.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/InstIterator.h>
#include <llvm/IR/LegacyPassManager.h>
#include <llvm/IR/Verifier.h>
#include <llvm/Linker/Linker.h>
#include <llvm/MC/TargetRegistry.h>
#include <llvm/Object/ELFObjectFile.h>
#include <llvm/Object/RelocationResolver.h>
#include <llvm/Passes/PassBuilder.h>
#include <llvm/Support/JSON.h>
#include <llvm/Support/VirtualFileSystem.h>
#include <llvm/Support/TargetSelect.h>
#include <llvm/Target/TargetMachine.h>
#include <llvm/TargetParser/Host.h>
#include <llvm/Transforms/Utils/Local.h>

namespace v9 {
using llvm::BasicBlock;
using llvm::Module;
using llvm::Value;
using Builder = llvm::IRBuilder<>;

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
    if (pclose(command) != 0 || !found || path[0] != '/')
        throw runtime_error("cannot locate the macOS SDK with xcrun");
    return std::filesystem::path(llvm::StringRef(path).rtrim().str()) / "usr/include";
#else
    return "/usr/include";
#endif
}

static llvm::IntrusiveRefCntPtr<llvm::vfs::FileSystem> compilerHeaders() {
    Dl_info library;
    if (!dladdr(reinterpret_cast<void *>(&clang::getClangFullVersion), &library))
        throw runtime_error("cannot locate libclang-cpp");
    auto compiler = (std::filesystem::canonical(library.dli_fname).parent_path() / CLANG_HEADERS_RELATIVE).lexically_normal();
    auto system = systemHeaders();
    for (const auto &directory : {compiler, system})
        if (!std::filesystem::is_regular_file(directory / "stdint.h"))
            throw runtime_error("missing C headers in " + directory.string());
    auto directory = [](const char *name, const std::filesystem::path &path) {
        return llvm::json::Object{{"type", "directory-remap"}, {"name", name}, {"external-contents", path.string()}};
    };
    string mapping;
    llvm::raw_string_ostream(mapping) << llvm::json::Value(llvm::json::Object{
        {"version", 0}, {"use-external-names", false}, {"redirecting-with", "redirect-only"},
        {"roots", llvm::json::Array{directory("/compiler", compiler), directory("/system", system)}}});
    using Redirect = llvm::vfs::RedirectingFileSystem;
    auto files = Redirect::create(llvm::MemoryBuffer::getMemBuffer(mapping), nullptr, "", nullptr,
                                  llvm::vfs::getRealFileSystem());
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
    clang::tooling::ToolInvocation compiler(
        {"clang", "-x", "c", "-std=c11", "-O3", "-gline-tables-only", "-fno-math-errno", "-nostdinc", "--no-default-config",
         "-isystem", "/compiler", "-isystem", "/system/" SYSTEM_ARCHITECTURE, "-isystem", "/system",
         "-fno-caret-diagnostics", "-fsyntax-only", key},
        std::make_unique<GenerateModule>(context, result), manager.get());
    string message;
    llvm::raw_string_ostream stream(message);
    clang::DiagnosticOptions options;
    options.ShowPresumedLoc = true;
    clang::TextDiagnosticPrinter printer(stream, options);
    compiler.setDiagnosticConsumer(&printer);
    if (!compiler.run() || !result)
        throw Failure(message.empty() ? "clang failed" : message, "clang", key);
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
                               location ? source + ":" + to_string(location.getLine()) + ":" +
                                              to_string(location.getCol())
                                        : source,
                               "kvspaceResolveOffset starts at the root. For repeated lookups use "
                               "kvspaceAnchorOf and a relative key");
        }
    }
    if (resolvesKey)
        throw Unsupported(
            "kvspaceResolveOffset needs runtime dispatch. Pass the resolved scalar to pure computation",
            source);
}

static string mathName(const llvm::CallBase &call) {
#define MATH_ARITY(name, count) {#name, count},
    static const std::map<string, unsigned> allowed{RWKERNEL_MATH_FUNCTIONS(MATH_ARITY)};
#undef MATH_ARITY
    auto callee = call.getCalledFunction();
    if (!callee || !callee->isDeclaration() || callee->isVarArg() || !call.getType()->isDoubleTy())
        return {};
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
            if (!mathName(*call).empty()) continue;
            if (!callee || !callee->isIntrinsic() || !callee->doesNotAccessMemory() ||
                !callee->hasFnAttribute(llvm::Attribute::Speculatable))
                throw Unsupported(
                    "external or effectful call: " + (callee ? callee->getName().str() : name), key);
        } else if (auto binary = llvm::dyn_cast<llvm::BinaryOperator>(&instruction)) {
            using Operation = llvm::Instruction;
            switch (binary->getOpcode()) {
            case Operation::FAdd:
            case Operation::FSub:
            case Operation::FMul:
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
                ((from->isIntegerTy(64) && to->isDoubleTy()) || (from->isDoubleTy() && to->isIntegerTy(64)))) continue;
            if (!from->isIntegerTy() || !llvm::isa<llvm::SIToFPInst, llvm::ZExtInst>(cast))
                throw Unsupported("unsupported scalar conversion: " + name, key);
        } else if (!llvm::isa<llvm::ReturnInst, llvm::ICmpInst, llvm::FCmpInst, llvm::SelectInst>(instruction)) {
            throw Unsupported(string("expected pure scalar arithmetic, found ") + instruction.getOpcodeName(),
                              key);
        }
    }
}

static string cType(const string &type) {
    if (type.contains('|')) return "RWKernelArgument";
    return type == "float64" ? "double" : "uint64_t";
}

static llvm::Function *importSource(Module &module, const Implementation &entry, size_t index,
                                    Diagnostics &diagnostics, bool standalone) {
    string leaf = entry.name.substr(entry.name.rfind('/') + 1);
    if (!leaf.starts_with('_') ||
        !std::ranges::all_of(leaf, [](unsigned char c) { return std::isalnum(c) || c == '_'; }))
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
            if (type == "double") name = "((Word){.bits=" + name + "}).number";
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
        source += "typedef union {uint64_t bits; double number;} Word;\n";
        if (result == "double") call = "((Word){.number=" + call + "}).bits";
        source += "int " + symbol + "(const uint64_t *reads,uint64_t *writes,uint8_t *types,void (*const *math)(void),uint64_t *state){";
        auto strings = argumentMask(entry.result) & (RWKERNEL_UTF8 | RWKERNEL_UTF32 | RWKERNEL_ASCII);
        if (dynamic || strings) source += "if(!types)return -" + to_string(EINVAL) + ";";
        for (size_t i = 0; i < entry.inputs.size(); ++i)
            if (entry.inputs[i] == "bool")
                source += "if(reads[" + to_string(i) + "]>1)return -" + to_string(EINVAL) + ";";
        if (entry.name == "_div" || entry.name == "_mod") {
            string type = entry.name == "_div" ? "int64|float64" : "int64";
            if (entry.inputs != vector<string>{type, type} || entry.result != type)
                throw Unsupported("invalid division signature", key);
            string integer = entry.name == "_div" ? "types[0]==RWKERNEL_INT64 && types[1]==RWKERNEL_INT64 && " : "";
            source += "if(" + integer + "!reads[1])return -" + to_string(EDOM) + ";";
        }
        if (result == "RWKernelArgument") {
            source += "RWKernelArgument result=" + call + ";"
                      "if(!(result.type & " + to_string(argumentMask(entry.result)) +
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
                      ";++i)if(types[i]==" + tag + "&&reads[i]==" + call + ")break;if(i==" + count +
                      ")return -" + to_string(EINVAL) + ";}";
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
                throw Unsupported("cannot prove result type " + entry.result + " for " + entry.name, key, "unproven-result");
        }
    }
    if (pair) {
        if (!wrapper->onlyReadsMemory()) throw Unsupported("expected read-only string computation", key);
    } else if (!standalone) checkFusion(*wrapper, entry.name, key);
    for (auto &function : *input)
        if (&function != wrapper && !function.isDeclaration())
            function.setLinkage(llvm::GlobalValue::InternalLinkage);
    wrapper->setAttributes({});
    wrapper->addFnAttr(llvm::Attribute::AlwaysInline);
    input->setDataLayout(module.getDataLayout());
    input->setTargetTriple(module.getTargetTriple());
    if (llvm::Linker::linkModules(module, std::move(input))) throw runtime_error("LLVM linking failed");
    auto linked = module.getFunction(symbol);
    if (!standalone) linked->setLinkage(llvm::GlobalValue::InternalLinkage);
    return linked;
}

static void reject(Builder &builder, Value *condition, Value *status) {
    auto function = builder.GetInsertBlock()->getParent();
    auto failure = BasicBlock::Create(builder.getContext(), "failure", function);
    auto next = BasicBlock::Create(builder.getContext(), "success", function);
    builder.CreateCondBr(condition, failure, next);
    builder.SetInsertPoint(failure);
    builder.CreateRet(status);
    builder.SetInsertPoint(next);
}

static Value *compute(Builder &builder, Module &module, const Instruction &step, vector<Value *> values) {
    auto &name = step.target;
    if (!step.implementation.empty()) {
        auto callee = module.getFunction(step.implementation);
        for (size_t i = 0; i < values.size(); ++i)
            if (callee->getArg(i)->getType()->isDoubleTy())
                values[i] = builder.CreateBitCast(values[i], builder.getDoubleTy());
        return builder.CreateBitCast(builder.CreateCall(callee, values), builder.getInt64Ty());
    }
    auto left = values[0];
    if (name == "_copy") return left;
    if (step.reads.front().type == "float64") {
        auto first = builder.CreateBitCast(left, builder.getDoubleTy());
        auto bits = [&](Value *result) { return builder.CreateBitCast(result, builder.getInt64Ty()); };
        if (name == "_neg") return bits(builder.CreateFNeg(first));
        auto second = builder.CreateBitCast(values.at(1), builder.getDoubleTy());
        if (name == "_add") return bits(builder.CreateFAdd(first, second));
        if (name == "_sub") return bits(builder.CreateFSub(first, second));
        if (name == "_mul") return bits(builder.CreateFMul(first, second));
        if (name == "_div") return bits(builder.CreateFDiv(first, second));
        using Predicate = llvm::CmpInst;
        static const std::map<string, Predicate::Predicate> predicates{
            {"_eq", Predicate::FCMP_OEQ}, {"_neq", Predicate::FCMP_UNE}, {"_lt", Predicate::FCMP_OLT},
            {"_le", Predicate::FCMP_OLE}, {"_gt", Predicate::FCMP_OGT}, {"_ge", Predicate::FCMP_OGE}};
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

struct Continuations {
    Builder &builder;
    llvm::Function *body;
    const Function &function;
    const std::map<string, Value *> &slots, &written, &saved;
    const std::map<uint32_t, BasicBlock *> &blocks;
    const LeafReturn &leaf;

    BasicBlock *block(const char *name) const { return BasicBlock::Create(builder.getContext(), name, body); }
    Value *address(Value *base, size_t index) const {
        return builder.CreateConstGEP1_64(builder.getInt64Ty(), base, index);
    }
    Value *field(size_t index) const { return address(body->getArg(body->arg_size() - 1), index); }
    Value *load(Value *pointer) const { return builder.CreateLoad(builder.getInt64Ty(), pointer); }
    Value *frame(Value *depth) const {
        auto first = field(RWKERNEL_ARGUMENTS + function.inputs.size() + function.optional.size());
        auto offset = builder.CreateMul(depth, builder.getInt64(function.frameWords));
        return builder.CreateGEP(builder.getInt64Ty(), first, offset);
    }

    Value *savedLocals(Value *record) const {
        return address(record, function.frameWords - function.localWords);
    }

    void bindShape(const string &name, Value *dimensions, Value *rank) const {
        auto view = saved.at(name);
        builder.CreateStore(dimensions, address(view, offsetof(KVLangArrayBinding, data) / sizeof(uint64_t)));
        builder.CreateStore(rank, address(view, offsetof(KVLangArrayBinding, elements) / sizeof(uint64_t)));
        builder.CreateStore(builder.getInt64(1), address(view, offsetof(KVLangArrayBinding, rank) / sizeof(uint64_t)));
        builder.CreateStore(rank, address(view, offsetof(KVLangArrayBinding, dimensions) / sizeof(uint64_t)));
        builder.CreateStore(builder.CreatePtrToInt(view, builder.getInt64Ty()), slots.at(name));
    }

    void saveShape(Value *view, Value *record, Value *absent) const {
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

    void spill(Value *record, bool reset) const {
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
                builder.CreateStore(builder.CreateSelect(absent, builder.getInt64(0), load(address(view, 1))), address(record, index + 2));
                index += 4;
            } else {
                auto key = builder.CreateSelect(absent, builder.getInt64(0), builder.getInt64(coordinate));
                auto value = builder.CreateSelect(absent, builder.getInt64(0), load(saved.at(name)));
                builder.CreateStore(key, address(record, index++));
                builder.CreateStore(value, address(record, index++));
            }
            if (reset) builder.CreateStore(builder.getInt8(RWKERNEL_UNINITIALIZED), written.at(name));
        }
    }

    void restore(Value *record) const {
        size_t index = 0;
        for (auto &[name, coordinate] : function.frameLocals) {
            auto key = load(address(record, index++));
            auto value = load(address(record, index++));
            bool shape = uint8_t(coordinate) == RWKERNEL_READ_ARRAY;
            auto absent = builder.CreateICmpEQ(shape ? value : key, builder.getInt64(0));
            auto tag = builder.CreateSelect(absent, builder.getInt8(RWKERNEL_UNINITIALIZED), builder.getInt8(coordinate));
            builder.CreateStore(tag, written.at(name));
            if (shape) {
                bindShape(name, address(record, index), value);
                index += KVLANG_XVALUE_COMPACT_MAX_AXES;
            } else builder.CreateStore(value, saved.at(name));
        }
    }

    void capture(Value *depth, Value *row, bool complete, BasicBlock *next) const {
        auto trace = body->getArg(body->arg_size() - 2);
        auto save = block("capture");
        auto write = block("capture.locals");
        builder.CreateCondBr(builder.CreateIsNull(trace), next, save);
        builder.SetInsertPoint(save);
        auto pointer = builder.getPtrTy();
        auto index = builder.getInt32Ty();
        auto callback = body->getParent()->getOrInsertFunction("kvlang.failure.frame", pointer, pointer,
                                                               index, index, index, index);
        auto values = builder.CreateCall(callback, {trace, depth, row, builder.getInt32(function.localWords / 2),
                                                   builder.getInt32(complete)});
        builder.CreateCondBr(builder.CreateIsNull(values), next, write);
        builder.SetInsertPoint(write);
        spill(values, false);
        builder.CreateBr(next);
    }

    void returnValue(const Operand &output, Value *result) const {
        if (output.name == "_") return;
        builder.CreateStore(result, slots.at(output.name));
        if (written.contains(output.name))
            builder.CreateStore(builder.getInt8(scalar(output.type)), written.at(output.name));
    }

    void enter() const {
        auto depth = load(field(RWKERNEL_DEPTH));
        reject(builder, builder.CreateICmpUGE(depth, load(field(RWKERNEL_DEPTH_LIMIT))), builder.getInt32(-EOVERFLOW));
        auto fresh = builder.CreateICmpEQ(depth, builder.getInt64(0));
        for (size_t i = 0; i < function.inputs.size(); ++i) {
            Value *value = body->getArg(1 + i);
            if (!readView(function.inputs[i].type))
                value = builder.CreateSelect(fresh, value, load(field(RWKERNEL_ARGUMENTS + i)));
            builder.CreateStore(value, slots.at(function.inputs[i].name));
        }
    }

    void bindInputs(const Instruction &call, const vector<Value *> &arguments) const {
        for (size_t i = 0; i < arguments.size(); ++i) {
            const auto &name = function.inputs[i].name;
            builder.CreateStore(arguments[i], slots.at(name));
            if (function.optional.contains(name))
                builder.CreateStore(builder.getInt64(call.reads[i].name == "_"), slots.at(name.substr(1)));
        }
    }

    void inlineLeaf(uint32_t row, const vector<Value *> &arguments) const {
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
                values[step.writes.front().name] = compute(builder, *body->getParent(), step, std::move(operands));
            }
        };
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

    void push(uint32_t row, const vector<Value *> &arguments) const {
        auto depth = load(field(RWKERNEL_DEPTH));
        auto next = builder.CreateAdd(depth, builder.getInt64(1));
        reject(builder, builder.CreateICmpUGE(next, load(field(RWKERNEL_DEPTH_LIMIT))), builder.getInt32(-EOVERFLOW));
        if (leaf.branch) inlineLeaf(row, arguments);
        auto record = frame(depth);
        builder.CreateStore(builder.getInt64(row), record);
        size_t index = 1;
        for (auto &name : function.continuations.at(row))
            builder.CreateStore(load(slots.at(name)), address(record, index++));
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

    void pop() const {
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
            builder.CreateCondBr(builder.CreateICmpNE(load(slots.at(output.name.substr(1))), builder.getInt64(0)), skip, commit);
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
            for (auto &name : live)
                builder.CreateStore(load(address(record, index++)), slots.at(name));
            returnValue(step.writes.front(), result);
            builder.CreateBr(blocks.at(step.successors.front()));
        }
    }
};

static string readProof(const Function &function, Coordinate location) {
    return "kvlang.unassigned." + instructionKey(function.name, location.first, location.second);
}

static string writeProof(const Function &function, const string &name) {
    return "kvlang.unwritten." + function.name + "/" + name;
}

struct LiteralPool {
    std::map<string, size_t> distances;
    size_t length = 0;

    Value *address(Builder &builder, Value *end, const string &bytes) {
        auto [entry, inserted] = distances.try_emplace(bytes, length + bytes.size());
        if (inserted) length = entry->second;
        return builder.CreateConstGEP1_64(builder.getInt8Ty(), end, -entry->second);
    }

    void append(Bytes &image) const {
        image.resize(image.size() + length);
        for (const auto &[bytes, distance] : distances)
            std::memcpy(image.data() + image.size() - distance, bytes.data(), bytes.size());
    }
};

static Value *bindText(Builder &builder, Value *view, Value *data, Value *bytes) {
    auto word = builder.getInt64Ty();
    builder.CreateStore(data, view);
    builder.CreateStore(bytes, builder.CreateConstGEP1_64(word, view, 1));
    return builder.CreatePtrToInt(view, word);
}

static Value *bindTextValue(Builder &builder, Value *view, Value *value) {
    auto header = builder.CreateIntToPtr(value, builder.getPtrTy());
    auto data = builder.CreateConstGEP1_64(builder.getInt8Ty(), header, KVSPACE_XVALUE_HEAD_LEN);
    auto bytes = builder.CreateAlignedLoad(builder.getInt64Ty(), header, llvm::Align(1));
    return bindText(builder, view, data, bytes);
}

static void lowerFunction(Module &module, const Function &function, uint32_t regionExit, bool captureFrames,
                          uint32_t sourceIndex, LiteralPool &literals) {
    bool region = regionExit != 0;
    auto body = module.getFunction("body." + function.name);
    auto imageEnd = body->getArg(body->arg_size() - 4);
    auto &context = module.getContext();
    Builder builder(BasicBlock::Create(context, "entry", body));
    auto word = builder.getInt64Ty();
    std::map<string, Value *> slots, written, unbound, pending;
    auto memberValue = builder.CreateAlloca(word);
    auto localWrite = builder.CreateAlloca(builder.getInt8Ty());
    builder.CreateStore(builder.getInt8(0), localWrite);
    auto omitted = builder.CreateAlloca(builder.getInt8Ty());
    builder.CreateStore(builder.getInt8(RWKERNEL_UNBOUND), omitted);
    for (size_t i = 0; i < function.inputs.size(); ++i) {
        const auto &name = function.inputs[i].name;
        if (function.optional.contains(name))
            unbound[name] = body->getArg(1 + function.inputs.size() + 2 * function.outputs.size() + i);
    }
    if (!region) {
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
            if (((function.optional.contains(output.name) || loopInput(output.type) == RWKERNEL_READ_ARRAY) &&
                 !function.inplace.contains(output.name)) ||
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
    std::map<uint32_t, BasicBlock *> blocks;
    std::map<const Operand *, std::pair<Value *, Value *>> fields;
    std::map<string, Value *> saved;
    std::map<const Operand *, Value *> textViews;
    auto allocateText = [&] { return builder.CreateAlloca(word, builder.getInt64(2)); };
    auto allocateField = [&](const Operand &operand) {
        if (operand.field.empty()) return;
        auto path = literals.address(builder, imageEnd, operand.field + operand.type + '\0');
        auto binding = loopInput(operand.type);
        size_t size = rwkernel_group_binding(binding) ? sizeof(KVLangGroupBinding) :
                      binding == RWKERNEL_READ_ARRAY ? sizeof(KVLangArrayBinding) : 0;
        auto result = size ? builder.CreateAlloca(word, builder.getInt64(size / sizeof(uint64_t))) : memberValue;
        fields.emplace(&operand, std::pair{path, result});
    };
    for (auto &[row, step] : function.rows) {
        if (step.target == "compactarray/_shape" && !saved.contains(step.writes.front().name))
            saved[step.writes.front().name] = builder.CreateAlloca(word, builder.getInt64(offsetof(KVLangArrayBinding, dimensions) / sizeof(uint64_t) + 1));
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
                if (output.name.starts_with('*')) saved[output.name] = builder.CreateLoad(builder.getPtrTy(), slot);
                else {
                    saved[output.name] = allocateText();
                    builder.CreateStore(saved.at(output.name), slot);
                }
            }
        }
        blocks[row] = BasicBlock::Create(context, "row" + to_string(row), body);
    }
    for (const auto &[name, slot] : slots) {
        if (!function.conditionalLocals.contains(name) && !function.frameLocals.contains(name)) continue;
        written[name] = builder.CreateAlloca(builder.getInt8Ty());
        builder.CreateStore(builder.getInt8(RWKERNEL_UNINITIALIZED), written[name]);
    }
    for (const auto &[name, coordinate] : function.frameLocals)
        if (!saved.contains(name))
            saved[name] = uint8_t(coordinate) == RWKERNEL_INTEGER_MAP ? builder.CreateAlloca(word) : slots.at(name);
    Continuations calls{builder, body, function, slots, written, saved, blocks, function.leaf};
    bool recursive = function.frameWords || !function.tail.empty();
    if (recursive) {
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
    reject(builder, builder.CreateICmpUGT(body->getArg(0), builder.getInt32(RWKERNEL_MAXIMUM_DEPTH)),
           builder.getInt32(-EOVERFLOW));
    auto depth = builder.CreateAdd(body->getArg(0), builder.getInt32(1));
    auto traceDepth = builder.CreateAlloca(builder.getInt32Ty());
    builder.CreateStore(body->getArg(body->arg_size() - 3), traceDepth);
    auto logicalDepth = [&]() -> Value * {
        auto base = builder.CreateLoad(builder.getInt32Ty(), traceDepth);
        if (!function.frameWords) return base;
        auto active = calls.load(calls.field(RWKERNEL_DEPTH));
        return builder.CreateAdd(base, builder.CreateTrunc(active, builder.getInt32Ty()));
    };
    for (size_t i = 0; region && i < function.outputs.size(); ++i) {
        auto &output = function.outputs[i];
        bool array = loopInput(output.type) == RWKERNEL_READ_ARRAY;
        bool parameter = output.name.starts_with("*[0,");
        if (array || function.inplace.contains(output.name) || rwkernel_group_binding(loopInput(output.type))) {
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
            if (function.inplace.contains(output.name))
                initial = builder.CreateSelect(builder.CreateICmpEQ(state, builder.getInt8(RWKERNEL_UNINITIALIZED)), state, initial);
        }
        if (array && function.inplace.contains(output.name)) continue;
        written[output.name] = builder.CreateAlloca(builder.getInt8Ty());
        builder.CreateStore(initial, written[output.name]);
    }
    builder.CreateBr(blocks.at(function.entry));
    auto missingBinding = [&](const string &name) {
        return recursive ? builder.CreateICmpNE(calls.load(slots.at(name.substr(1))), builder.getInt64(0))
                         : unbound.at(name);
    };
    uint32_t currentRow = 0;
    auto location = [&](int32_t coordinate) { return uint64_t(sourceIndex) << 32 | uint32_t(coordinate); };
    auto finish = [&](uint32_t resume) {
        for (size_t i = 0; region && i < function.outputs.size(); ++i) {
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
            if (array && function.inplace.contains(output.name)) continue;
            auto index = 1 + function.inputs.size() + i;
            if (!array && !rwkernel_group_binding(loopInput(output.type)))
                builder.CreateStore(builder.CreateLoad(word, slots.at(output.name)), body->getArg(index));
            Value *tag = builder.getInt8(scalar(output.type));
            if (written.contains(output.name))
                tag = builder.CreateLoad(builder.getInt8Ty(), written.at(output.name));
            builder.CreateStore(tag, body->getArg(index + function.outputs.size()));
        }
        if (region && !function.frameLocals.empty()) {
            auto done = calls.block("exit");
            calls.capture(builder.getInt32(0), builder.getInt32(resume), true, done);
            builder.SetInsertPoint(done);
        }
        builder.CreateRet(builder.getInt32(resume));
    };
    auto failure = BasicBlock::Create(context, "failure", body);
    builder.SetInsertPoint(failure);
    auto failureStatus = builder.CreatePHI(builder.getInt32Ty(), 1);
    auto failureRow = builder.CreatePHI(builder.getInt32Ty(), 1);
    auto propagate = [&](Value *condition, Value *status, uint32_t row, uint64_t origin) {
        auto failed = BasicBlock::Create(context, "failed", body);
        auto next = BasicBlock::Create(context, "success", body);
        builder.CreateCondBr(condition, failed, next);
        builder.SetInsertPoint(failed);
        if (origin) builder.CreateStore(builder.getInt64(origin), body->getArg(body->arg_size() - 1));
        failureStatus->addIncoming(status, failed);
        failureRow->addIncoming(builder.getInt32(row), failed);
        builder.CreateBr(failure);
        builder.SetInsertPoint(next);
    };
    auto failAtRow = [&](Value *failure, Value *status, uint32_t row) {
        if (!function.writesElements) return propagate(failure, status, row, location(row));
        auto resume = BasicBlock::Create(context, "resume", body);
        auto success = BasicBlock::Create(context, "success", body);
        builder.CreateCondBr(failure, resume, success);
        builder.SetInsertPoint(resume);
        finish(row);
        builder.SetInsertPoint(success);
    };
    auto requireBinding = [&](const string &name) {
        if (unbound.contains(name)) failAtRow(missingBinding(name), builder.getInt32(-ENOLINK), currentRow);
    };
    auto proveAssigned = [&](Value *missing, const string &symbol) {
        auto failure = calls.block("unassigned");
        auto success = calls.block("assigned");
        builder.CreateCondBr(missing, failure, success);
        builder.SetInsertPoint(failure);
        auto check = module.getOrInsertFunction(symbol, builder.getInt32Ty());
        builder.CreateRet(builder.CreateCall(check));
        builder.SetInsertPoint(success);
    };
    auto load = [&](const Operand &value, int column = 0) -> Value * {
        if (value.name == "_") return builder.getInt64(0);
        if (value.name.empty()) return builder.getInt64(value.bits);
        requireBinding(value.name);
        if ((!value.isMember() && function.inplace.contains(value.name) && scalar(value.type)) || function.conditionalLocals.contains(value.name)) {
            auto state = builder.CreateLoad(builder.getInt8Ty(), written.at(value.name));
            auto missing = builder.CreateICmpEQ(state, builder.getInt8(RWKERNEL_UNINITIALIZED));
            Coordinate location{currentRow, column};
            if (function.unprovenReads.contains(location))
                proveAssigned(missing, readProof(function, location));
            else
                failAtRow(missing, builder.getInt32(-ENOENT), currentRow);
        }
        auto argument = builder.CreateLoad(word, slots.at(value.name));
        if (loopInput(value.type) == RWKERNEL_READ_ARRAY &&
            (written.contains(value.name) || function.inplace.contains(value.name)))
            failAtRow(builder.CreateIsNull(argument), builder.getInt32(-ENOENT), currentRow);
        if (!value.isMember()) return argument;
        auto pointer = builder.getPtrTy();
        if (value.memberIndex) {
            auto read = module.getOrInsertFunction(integerMemberLookup, builder.getInt32Ty(), pointer, word, pointer);
            auto status = builder.CreateCall(read, {builder.CreateIntToPtr(argument, pointer),
                                                   builder.getInt64(*value.memberIndex), memberValue});
            failAtRow(builder.CreateICmpNE(status, builder.getInt32(0)), status, currentRow);
            return builder.CreateLoad(word, memberValue);
        }
        auto [path, result] = fields.at(&value);
        auto type = builder.CreateConstGEP1_64(builder.getInt8Ty(), path, value.field.size());
        auto read = module.getOrInsertFunction(structureFieldLookup, builder.getInt32Ty(), pointer, pointer, word, pointer, pointer);
        auto status = builder.CreateCall(read, {builder.CreateIntToPtr(argument, pointer), path,
                                               builder.getInt64(value.field.size()), type, result});
        failAtRow(builder.CreateICmpNE(status, builder.getInt32(0)), status, currentRow);
        if (rwkernel_group_binding(loopInput(value.type)) || loopInput(value.type) == RWKERNEL_READ_ARRAY)
            return builder.CreatePtrToInt(result, word);
        auto fieldValue = builder.CreateLoad(word, result);
        if (value.type == "[]char/utf32")
            return bindTextValue(builder, textViews.at(&value), fieldValue);
        return fieldValue;
    };
    std::map<string, Value *> writeGroups;
    auto memberIndex = [&](const MemberIndex &key) -> Value * {
        if (auto constant = std::get_if<uint64_t>(&key)) return builder.getInt64(*constant);
        return calls.load(saved.at(std::get<string>(key)));
    };
    for (auto &[row, step] : function.rows) {
        currentRow = row;
        builder.SetInsertPoint(blocks.at(row));
        if (step.target == "_return") {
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
            if (function.frameWords) calls.pop();
            else finish(region && row != regionExit ? row : 0);
            continue;
        }
        auto next = blocks.at(step.successors.at(0));
        if (step.target == "_goto") {
            builder.CreateBr(next);
            continue;
        }
        if (step.target == "_branch") {
            builder.CreateCondBr(builder.CreateICmpNE(load(step.reads[0], -1), builder.getInt64(0)), next,
                                 blocks.at(step.successors[1]));
            continue;
        }
        vector<Value *> arguments;
        bool checkBinding = step.target == "_isnullptr";
        if (!checkBinding) {
            for (size_t i = 0; i < step.reads.size(); ++i) {
                const auto &value = step.reads[i];
                if (step.function && utf32Literal(value))
                    arguments.push_back(bindText(builder, textViews.at(&value),
                                                 literals.address(builder, imageEnd, value.characters),
                                                 builder.getInt64(value.characters.size())));
                else arguments.push_back(load(value, -int(i + 1)));
            }
        }
        if (function.continuations.contains(row)) {
            calls.push(row, arguments);
            continue;
        }
        if (function.tail.contains(row)) {
            for (auto &output : step.writes) requireBinding(output.name);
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
            continue;
        }
        if (step.target == "kvlang/_resolvekey") {
            const auto &name = step.writes.front().name;
            if (saved.contains(name)) {
                builder.CreateStore(arguments[1], saved.at(name));
                builder.CreateStore(builder.getInt8(RWKERNEL_INTEGER_MAP), written.at(name));
            }
        }
        Value *memberResult = nullptr;
        if (step.utf32Access()) {
            requireBinding(step.writes.front().name);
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
                auto invalid = builder.CreateOr(builder.CreateICmpUGT(start, end),
                                                builder.CreateICmpUGT(end, builder.CreateLShr(bytes, 2)));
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
                if (step.target == "string/_len") result = builder.getInt64(length);
                else if (index >= length) failAtRow(builder.getTrue(), builder.getInt32(-ERANGE), row);
                else result = builder.getInt64(llvm::support::endian::read32le(text.characters.data() + 4 * index));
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
        } else if (step.implementation == integerMemberAddress) {
            const auto &name = step.writes.front().name;
            writeGroups[name] = arguments[0];
            builder.CreateStore(arguments[1], slots.at(name));
        } else if (step.implementation == integerMemberLookup) {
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
            requireBinding(output.name);
            if (step.target == "_eq") present = builder.CreateNot(present);
            Value *value = output.type == "bool" ? builder.CreateZExt(present, word) : builder.CreateLoad(word, memberValue);
            builder.CreateStore(value, slots.at(output.name));
        } else if (arrayRead(step.target) || step.target == "compactarray/_set") {
            auto &output = step.writes.front();
            requireBinding(output.name);
            bool write = step.target == "compactarray/_set";
            auto view = builder.CreateIntToPtr(write ? load(output) : arguments[0], builder.getPtrTy());
            auto field = [&](size_t offset) -> Value * {
                return builder.CreateLoad(word, builder.CreateConstGEP1_64(builder.getInt8Ty(), view, offset));
            };
            if (step.target == "compactarray/_shape") {
                auto axes = builder.CreateConstGEP1_64(builder.getInt8Ty(), view, offsetof(KVLangArrayBinding, dimensions));
                calls.bindShape(output.name, axes, field(offsetof(KVLangArrayBinding, rank)));
            } else if (step.target == "compactarray/_numel") {
                builder.CreateStore(field(offsetof(KVLangArrayBinding, elements)), slots.at(output.name));
            } else {
                auto array = builder.CreateLoad(builder.getPtrTy(), view);
                auto rank = step.reads.size() - 1;
                bool variable = (write ? output : step.reads.front()).type.starts_with("[+]");
                Value *axes = variable ? field(offsetof(KVLangArrayBinding, rank)) : nullptr;
                Value *offset = builder.getInt64(0);
                for (size_t axis = 0; axis < rank; ++axis) {
                    if (variable)
                        failAtRow(builder.CreateICmpULE(axes, builder.getInt64(axis)), builder.getInt32(-EINVAL), row);
                    auto width = step.dimensions.empty()
                        ? field(offsetof(KVLangArrayBinding, dimensions) + sizeof(int64_t) * axis)
                        : builder.getInt64(step.dimensions[axis]);
                    auto index = arguments[axis + !write];
                    failAtRow(builder.CreateICmpUGE(index, width), builder.getInt32(-ERANGE), row);
                    offset = builder.CreateAdd(builder.CreateMul(offset, width), index);
                }
                if (variable)
                    failAtRow(builder.CreateICmpNE(axes, builder.getInt64(rank)), builder.getInt32(-EINVAL), row);
                auto address = builder.CreateGEP(word, array, offset);
                if (write)
                    builder.CreateAlignedStore(arguments.back(), address, llvm::Align(1));
                else
                    builder.CreateStore(builder.CreateAlignedLoad(word, address, llvm::Align(1)), slots.at(output.name));
            }
        } else if (step.function) {
            Value *calleeDepth = depth;
            if (function.frameWords) {
                auto active = builder.CreateSub(builder.getInt64(RWKERNEL_MAXIMUM_DEPTH + 2), calls.load(calls.field(RWKERNEL_DEPTH_LIMIT)));
                calleeDepth = builder.CreateTrunc(builder.CreateAdd(active, calls.load(calls.field(RWKERNEL_DEPTH))), builder.getInt32Ty());
            }
            arguments.insert(arguments.begin(), calleeDepth);
            for (auto &output : step.writes) {
                requireBinding(output.name);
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
            if (step.memberWrite) memberResult = builder.CreateLoad(word, memberValue);
        } else {
            Value *result;
            if (checkBinding && region && slots.contains(step.reads.front().name)) {
                result = load(step.reads.front());
            } else if (numericConversion(step.target) && step.implementation.empty()) {
                result = arguments.front();
                if (step.reads.front().type != step.writes.front().type) {
                    auto floating = builder.getDoubleTy();
                    if (step.target == "_float64") {
                        result = builder.CreateBitCast(builder.CreateSIToFP(result, floating), word);
                    } else {
                        auto number = builder.CreateBitCast(result, floating);
                        auto lower = builder.CreateFCmpOGE(number, llvm::ConstantFP::get(floating, -0x1p63));
                        auto upper = builder.CreateFCmpOLT(number, llvm::ConstantFP::get(floating, 0x1p63));
                        failAtRow(builder.CreateNot(builder.CreateAnd(lower, upper)), builder.getInt32(-ERANGE), row);
                        result = builder.CreateFPToSI(number, word);
                    }
                }
            } else if (checkBinding) {
                auto name = "*" + step.reads.front().name;
                result = unbound.contains(name) ? builder.CreateZExt(missingBinding(name), word) : builder.getInt64(0);
            } else {
                if ((step.target == "_div" || step.target == "_mod") && step.reads.front().type == "int64")
                    failAtRow(builder.CreateICmpEQ(arguments[1], builder.getInt64(0)), builder.getInt32(-EDOM), row);
                result = compute(builder, module, step, std::move(arguments));
            }
            auto &output = step.writes.front();
            if (!step.implementation.empty() && output.type == "bool")
                failAtRow(builder.CreateICmpUGT(result, builder.getInt64(1)), builder.getInt32(-EINVAL), row);
            requireBinding(output.name);
            if (step.memberWrite) memberResult = result;
            else builder.CreateStore(result, slots.at(output.name));
        }
        if (step.memberWrite) {
            const auto &write = *step.memberWrite;
            const auto &output = step.writes.front();
            auto key = memberIndex(write.key);
            for (const auto &source : write.sources)
                failAtRow(builder.CreateICmpEQ(key, memberIndex(source)), builder.getInt32(-EINVAL), row);
            auto pointer = builder.getPtrTy();
            auto target = std::get_if<string>(&write.key);
            auto mapping = builder.CreateIntToPtr(target ? writeGroups.at(*target) : load(output), pointer);
            auto store = module.getOrInsertFunction(integerMemberStore, builder.getInt32Ty(), pointer, word, word);
            auto status = builder.CreateCall(store, {mapping, key, memberResult});
            failAtRow(builder.CreateICmpNE(status, builder.getInt32(0)), status, row);
        }
        for (auto &output : step.writes) {
            if ((!step.function || step.memberWrite) && written.contains(output.name)) {
                uint8_t marker = step.target == "compactarray/_set" ? (output.isMember() ? RWKERNEL_STRUCTURE_VIEW : RWKERNEL_WRITE_ARRAY) :
                                 output.type == "[]char/utf32" ? RWKERNEL_WRITE_TEXT :
                                 step.memberWrite ? loopInput(output.type) :
                                 function.recovery.contains(output.name) ? 1 : scalar(output.type);
                builder.CreateStore(builder.getInt8(marker), written.at(output.name));
            }
            if (pending.contains(output.name)) builder.CreateStore(builder.getFalse(), pending.at(output.name));
        }
        builder.CreateBr(next);
    }
    builder.SetInsertPoint(failure);
    if (!captureFrames || !failureRow->getNumIncomingValues()) {
        builder.CreateRet(failureStatus);
        return;
    }
    auto finishFailure = calls.block("failure.return");
    auto resume = function.frameWords ? calls.block("failure.caller") : finishFailure;
    calls.capture(logicalDepth(), failureRow, true, resume);
    if (function.frameWords) {
        builder.SetInsertPoint(resume);
        auto unwind = calls.block("failure.unwind");
        auto depth = calls.load(calls.field(RWKERNEL_DEPTH));
        builder.CreateCondBr(builder.CreateICmpEQ(depth, builder.getInt64(0)), finishFailure, unwind);
        builder.SetInsertPoint(unwind);
        auto previous = builder.CreateSub(depth, builder.getInt64(1));
        auto record = calls.frame(previous);
        builder.CreateStore(previous, calls.field(RWKERNEL_DEPTH));
        calls.restore(calls.savedLocals(record));
        failureRow->addIncoming(builder.CreateTrunc(calls.load(record), builder.getInt32Ty()), unwind);
        failureStatus->addIncoming(failureStatus, unwind);
        builder.CreateBr(failure);
    }
    builder.SetInsertPoint(finishFailure);
    builder.CreateRet(failureStatus);
}

static llvm::Function *buildModule(Module &module, const Kernel &kernel, Diagnostics &diagnostics, LiteralPool &literals) {
    auto &context = module.getContext();
    Builder builder(context);
    auto word = builder.getInt64Ty();
    auto pointer = builder.getPtrTy();
    auto status = builder.getInt32Ty();
    if (kernel.standalone())
        return importSource(module, kernel.implementations.front(), 0, diagnostics, true);
    for (size_t i = 0; i < kernel.implementations.size(); ++i)
        importSource(module, kernel.implementations[i], i, diagnostics, false);
    for (auto &function : kernel.functions) {
        vector<llvm::Type *> types{status};
        types.insert(types.end(), function.inputs.size(), word);
        types.insert(types.end(), 2 * function.outputs.size(), pointer);
        types.insert(types.end(), function.inputs.size(), builder.getInt1Ty());
        types.push_back(pointer);
        types.push_back(status);
        types.insert(types.end(), 2, pointer);
        auto signature = llvm::FunctionType::get(status, types, false);
        auto body = llvm::Function::Create(signature, llvm::GlobalValue::InternalLinkage,
                                           "body." + function.name, module);
        body->addFnAttr(llvm::Attribute::AlwaysInline);
    }
    auto &root = kernel.functions.front();
    for (auto &function : kernel.functions) {
        auto source = std::ranges::find(kernel.sources, function.name, &std::pair<string, int64_t>::first);
        lowerFunction(module, function, kernel.region() && &function == &root ? *kernel.exits.begin() : 0, !kernel.region(),
                      source - kernel.sources.begin() + 1, literals);
    }
    vector<llvm::Type *> parameters(7, pointer);
    auto signature = llvm::FunctionType::get(status, parameters, false);
    auto symbol = kernel.name.substr(kernel.name.rfind('/') + 1);
    auto entry = llvm::Function::Create(signature, llvm::GlobalValue::ExternalLinkage, symbol, module);
    builder.SetInsertPoint(BasicBlock::Create(context, "entry", entry));
    vector<Value *> arguments{builder.getInt32(1)}, unbound;
    for (size_t i = 0; i < root.inputs.size(); ++i) {
        auto address = builder.CreateConstGEP1_64(word, entry->getArg(0), i);
        Value *input = builder.CreateLoad(word, address);
        Value *missing = builder.getFalse();
        if (root.optional.contains(root.inputs[i].name)) {
            auto pointer = builder.CreateConstGEP1_64(builder.getInt8Ty(), entry->getArg(2), i);
            auto tag = builder.CreateLoad(builder.getInt8Ty(), pointer);
            missing = builder.CreateICmpEQ(tag, builder.getInt8(RWKERNEL_UNBOUND));
            input = builder.CreateSelect(missing, builder.getInt64(0), input);
        }
        unbound.push_back(missing);
        if (root.inputs[i].type == "[]char/utf32") {
            auto view = builder.CreateAlloca(word, builder.getInt64(2));
            auto present = BasicBlock::Create(context, "text.bound", entry);
            auto next = BasicBlock::Create(context, "text.ready", entry);
            builder.CreateCondBr(missing, next, present);
            builder.SetInsertPoint(present);
            bindTextValue(builder, view, input);
            builder.CreateBr(next);
            builder.SetInsertPoint(next);
            input = builder.CreatePtrToInt(view, word);
        }
        if (root.inputs[i].type == "bool") {
            input = builder.CreateFreeze(input);
            reject(builder, builder.CreateICmpUGT(input, builder.getInt64(1)), builder.getInt32(-EINVAL));
        }
        arguments.push_back(input);
    }
    for (size_t i = 0; i < root.outputs.size(); ++i)
        arguments.push_back(builder.CreateConstGEP1_64(word, entry->getArg(1), i));
    for (size_t i = 0; i < root.outputs.size(); ++i)
        arguments.push_back(builder.CreateConstGEP1_64(builder.getInt8Ty(), entry->getArg(2), root.inputs.size() + i));
    arguments.insert(arguments.end(), unbound.begin(), unbound.end());
    arguments.push_back(entry->getArg(6));
    arguments.push_back(builder.getInt32(0));
    arguments.push_back(entry->getArg(5));
    arguments.push_back(entry->getArg(4));
    Value *result = builder.CreateCall(module.getFunction("body." + root.name), arguments);
    if (kernel.region() && !root.writesElements)
        result = builder.CreateSelect(builder.CreateICmpSGE(result, builder.getInt32(0)), result, builder.getInt32(-ENOEXEC));
    builder.CreateRet(result);
    if (llvm::verifyModule(module, &llvm::errs())) throw runtime_error("invalid LLVM module");
    return entry;
}

static void optimize(Module &module, llvm::TargetMachine &machine) {
    llvm::LoopAnalysisManager loops;
    llvm::FunctionAnalysisManager functions;
    llvm::CGSCCAnalysisManager components;
    llvm::ModuleAnalysisManager modules;
    llvm::PipelineTuningOptions options;
    options.LoopVectorization = false;
    options.SLPVectorization = false;
    llvm::PassBuilder builder(&machine, options);
    builder.registerModuleAnalyses(modules);
    builder.registerCGSCCAnalyses(components);
    builder.registerFunctionAnalyses(functions);
    builder.registerLoopAnalyses(loops);
    builder.crossRegisterProxies(loops, functions, components, modules);
    auto passes = builder.buildPerModuleDefaultPipeline(llvm::OptimizationLevel::O3);
    passes.run(module, modules);
    if (llvm::verifyModule(module, &llvm::errs())) throw runtime_error("invalid optimized LLVM module");
}

template <class T> static T checked(llvm::Expected<T> result) {
    if (!result) throw runtime_error(llvm::toString(result.takeError()));
    return std::move(*result);
}

static Bytes machineCode(Module &module, llvm::TargetMachine &machine, const string &symbol) {
    llvm::SmallVector<char, 0> output;
    llvm::raw_svector_ostream stream(output);
    llvm::legacy::PassManager passes;
    if (machine.addPassesToEmitFile(passes, stream, nullptr, llvm::CodeGenFileType::ObjectFile))
        throw runtime_error("cannot emit native object");
    passes.run(module);
    auto object =
        checked(llvm::object::ObjectFile::createObjectFile(llvm::MemoryBufferRef(stream.str(), "kernel")));
    string expected = object->isMachO() ? "_" + symbol : symbol;
    for (auto item : object->symbols()) {
        if (checked(item.getName()) != expected || checked(item.getType()) != llvm::object::SymbolRef::ST_Function)
            continue;
        auto section = checked(item.getSection());
        if (section == object->section_end() || !section->isText() ||
            checked(item.getAddress()) != section->getAddress())
            throw Unsupported(symbol + ": expected entry at beginning of code");
        auto code = checked(section->getContents());
        if (code.empty()) throw Unsupported(symbol + ": empty code");
        Bytes image(code.bytes_begin(), code.bytes_end());
        std::map<uint64_t, size_t> offsets;
        for (auto candidate : object->sections()) {
            if (candidate.relocation_begin() == candidate.relocation_end() ||
                (candidate != *section && checked(candidate.getRelocatedSection()) != section))
                continue;
            if (!object->isELF() || object->getArch() != llvm::Triple::x86_64)
                throw Unsupported(symbol + ": code needs relocation");
            auto [supports, resolve] = llvm::object::getRelocationResolver(*object);
            for (const auto &reference : candidate.relocations()) {
                auto target = reference.getSymbol();
                if (reference.getType() != llvm::ELF::R_X86_64_PC32 || !supports(reference.getType()) ||
                    target == object->symbol_end() || reference.getOffset() + 4 > code.size())
                    throw Unsupported(symbol + ": unsupported code relocation");
                auto constant = checked(target->getSection());
                if (constant == object->section_end() || !checked(constant->getName()).starts_with(".rodata.cst") ||
                    constant->getAlignment().value() > 16)
                    throw Unsupported(symbol + ": expected local constant pool");
                auto [offset, added] = offsets.try_emplace(constant->getIndex());
                if (added) {
                    auto bytes = checked(constant->getContents());
                    image.resize(llvm::alignTo(image.size(), constant->getAlignment()));
                    offset->second = image.size();
                    image.insert(image.end(), bytes.bytes_begin(), bytes.bytes_end());
                }
                auto address = offset->second + checked(target->getValue());
                auto displacement = llvm::object::resolveRelocation(resolve, reference, address, 0);
                llvm::support::endian::write32le(image.data() + reference.getOffset(), displacement);
            }
        }
        return image;
    }
    throw Unsupported("missing entry " + symbol);
}

static string bindCalls(llvm::Function &entry) {
    std::map<string, unsigned> slots;
    string names;
    for (auto &instruction : llvm::instructions(entry)) {
        auto call = llvm::dyn_cast<llvm::CallInst>(&instruction);
        if (!call) continue;
        if (auto target = call->getCalledFunction(); target &&
            (target->getName() == integerMemberLookup || target->getName() == integerMemberStore ||
             target->getName() == structureFieldLookup || target->getName() == "kvlang.failure.frame")) {
            Builder builder(call);
            auto address = builder.CreateConstGEP1_64(builder.getPtrTy(), call->getArgOperand(0),
                                                      target->getName() == integerMemberStore);
            call->setCalledOperand(builder.CreateLoad(builder.getPtrTy(), address));
            continue;
        }
        auto name = mathName(*call);
        if (name.empty()) {
            auto callee = call->getCalledFunction();
            if (callee && callee->isIntrinsic()) continue;
            throw Unsupported("unbound external call: " + (callee ? callee->getName().str() : "indirect"));
        }
        auto [position, added] = slots.emplace(name, slots.size());
        if (added) names.append(name).push_back('\0');
        Builder builder(call);
        auto address = builder.CreateConstGEP1_64(builder.getPtrTy(), entry.getArg(3), position->second);
        call->setCalledOperand(builder.CreateLoad(builder.getPtrTy(), address));
    }
    if (!names.empty()) entry.setAttributes({});
    return names;
}

class AssignmentProof {
    using Formula = clang::dataflow::Formula;
    llvm::DominatorTree dominance;
    clang::dataflow::Arena arena;
    clang::dataflow::WatchedLiteralsSolver solver{100'000};
    llvm::DenseMap<Value *, const Formula *> predicates;

    const Formula &nonzero(Value *value) {
        if (auto number = llvm::dyn_cast<llvm::ConstantInt>(value)) return arena.makeLiteral(!number->isZero());
        if (llvm::isa<llvm::UndefValue>(value)) return arena.makeAtomRef(arena.makeAtom());
        if (auto known = predicates.lookup(value)) return *known;
        auto &result = expression(value);
        predicates[value] = &result;
        return result;
    }

    const Formula &expression(Value *value) {
        if (auto test = llvm::dyn_cast<llvm::ICmpInst>(value); test && test->isEquality()) {
            auto left = test->getOperand(0), right = test->getOperand(1);
            auto constant = llvm::dyn_cast<llvm::ConstantInt>(right);
            if (left->getType()->isIntegerTy(1) || (constant && constant->isZero())) {
                auto &same = arena.makeEquals(nonzero(left), nonzero(right));
                return test->getPredicate() == llvm::CmpInst::ICMP_EQ ? same : arena.makeNot(same);
            }
        }
        if (auto operation = llvm::dyn_cast<llvm::BinaryOperator>(value)) {
            auto left = operation->getOperand(0), right = operation->getOperand(1);
            if (operation->getOpcode() == llvm::Instruction::Or)
                return arena.makeOr(nonzero(left), nonzero(right));
            if (value->getType()->isIntegerTy(1)) {
                if (operation->getOpcode() == llvm::Instruction::And)
                    return arena.makeAnd(nonzero(left), nonzero(right));
                if (operation->getOpcode() == llvm::Instruction::Xor)
                    return arena.makeNot(arena.makeEquals(nonzero(left), nonzero(right)));
            }
        }
        return arena.makeAtomRef(arena.makeAtom());
    }

  public:
    explicit AssignmentProof(llvm::Function &entry) : dominance(entry) {}

    bool impossible(BasicBlock *block) {
        vector<const Formula *> conditions;
        for (auto node = dominance.getNode(block); node; node = node->getIDom()) {
            auto parent = node->getBlock();
            auto branch = llvm::dyn_cast<llvm::CondBrInst>(parent->getTerminator());
            if (!branch || branch->getSuccessor(0) == branch->getSuccessor(1)) continue;
            for (unsigned side = 0; side < 2; ++side) {
                if (!dominance.dominates(llvm::BasicBlockEdge(parent, branch->getSuccessor(side)), block)) continue;
                auto &test = nonzero(branch->getCondition());
                conditions.push_back(side ? &arena.makeNot(test) : &test);
            }
        }
        return solver.solve(conditions).getStatus() == clang::dataflow::Solver::Result::Status::Unsatisfiable;
    }
};

MachineCode generate(const Kernel &kernel, bool emit, Diagnostics &diagnostics) {
    llvm::InitializeNativeTarget();
    llvm::InitializeNativeTargetAsmPrinter();
    llvm::Triple triple(llvm::sys::getDefaultTargetTriple());
    string error;
    auto target = llvm::TargetRegistry::lookupTarget(triple, error);
    if (!target) throw runtime_error(error);
    std::unique_ptr<llvm::TargetMachine> machine(
        target->createTargetMachine(triple, "generic", "", llvm::TargetOptions(), llvm::Reloc::PIC_,
                                    std::nullopt, llvm::CodeGenOptLevel::Aggressive));
    llvm::LLVMContext context;
    Module module(kernel.name, context);
    module.setTargetTriple(triple);
    module.setDataLayout(machine->createDataLayout());
    LiteralPool literals;
    auto entry = buildModule(module, kernel, diagnostics, literals);
    entry->addFnAttr("no-jump-tables", "true");
    optimize(module, *machine);
    std::optional<AssignmentProof> proof;
    vector<llvm::CallInst *> dead;
    auto proven = [&](const string &symbol) {
        auto check = module.getFunction(symbol);
        if (!check || check->use_empty()) return true;
        if (!proof) proof.emplace(*entry);
        for (auto use : check->users()) {
            auto call = llvm::dyn_cast<llvm::CallInst>(use);
            if (!call || call->getFunction() != entry || !proof->impossible(call->getParent())) return false;
            dead.push_back(call);
        }
        return true;
    };
    for (auto &function : kernel.functions) {
        for (auto location : function.unprovenReads) {
            if (proven(readProof(function, location))) continue;
            auto [row, column] = location;
            const string &name = function.rows.at(row).reads.at(-column - 1).name;
            throw Failure("cannot prove assignment to " + name + " before this read", "unassigned",
                          instructionKey(function.name, row, column));
        }
        for (auto &[name, row] : function.unprovenWrites) {
            if (proven(writeProof(function, name))) continue;
            auto origin = "/lib/" + function.name + "/.param/" + name.substr(1);
            Failure missing("cannot prove a required output is written on every normal return path", "missing-write", origin);
            missing.notes.push_back({instructionKey(function.name, row), "return may be reached without writing " + name});
            throw missing;
        }
    }
    for (auto call : dead) llvm::changeToUnreachable(call);
    if (!dead.empty()) optimize(module, *machine);
    auto math = bindCalls(*entry);
    for (auto &function : llvm::make_early_inc_range(module))
        if (function.isDeclaration() && function.use_empty()) function.eraseFromParent();
    if (llvm::verifyModule(module, &llvm::errs())) throw runtime_error("invalid call bindings");
    for (auto &function : module)
        if (&function != entry && !function.isIntrinsic())
            throw Unsupported(kernel.name + ": LLVM did not fully inline " + function.getName().str());
    bool canFail = false;
    for (auto &block : *entry) {
        if (auto result = llvm::dyn_cast<llvm::ReturnInst>(block.getTerminator())) {
            auto constant = llvm::dyn_cast<llvm::ConstantInt>(result->getReturnValue());
            canFail |= !constant || !constant->isZero();
        }
    }
    if (emit) {
        module.print(llvm::outs(), nullptr);
        return {};
    }
    if (!triple.isAArch64() && triple.getArch() != llvm::Triple::x86_64)
        throw Unsupported("unsupported processor " + triple.getArchName().str());
    auto image = machineCode(module, *machine, entry->getName().str());
    literals.append(image);
    return {RWKERNEL_CPU_ARCHITECTURE, std::move(image), canFail, math};
}
}
