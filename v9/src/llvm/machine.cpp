#include "lowering.hpp"
#include <rwkernel_argument.h>
#include <llvm/BinaryFormat/MachO.h>
#include <llvm/IR/LegacyPassManager.h>
#include <llvm/IR/Verifier.h>
#include <llvm/MC/TargetRegistry.h>
#include <llvm/Object/ELFObjectFile.h>
#include <llvm/Object/RelocationResolver.h>
#include <llvm/Passes/PassBuilder.h>
#include <llvm/Support/Endian.h>
#include <llvm/Support/TargetSelect.h>
#include <llvm/Target/TargetMachine.h>
#include <llvm/TargetParser/Host.h>

namespace v9 {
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

static void bindAppleLiteral(uint8_t *instruction, uint64_t kind, int64_t displacement) {
    auto word = llvm::support::endian::read32le(instruction);
    bool loadScalar = (word & 0xbbfffc00) == 0xb9400000;
    bool loadVector = (word & 0xfffffc00) == 0x3dc00000;
    if (kind == llvm::MachO::ARM64_RELOC_PAGEOFF12 && (loadScalar || loadVector)) return;
    if (kind != llvm::MachO::ARM64_RELOC_PAGE21 || (word & 0xffffffe0) != 0x90000000 ||
        !llvm::isInt<21>(displacement) || displacement % 4)
        throw Unsupported("expected nearby AArch64 literal");
    auto destination = word & 31;
    auto relativeAddress = 0x10000000 | ((uint32_t(displacement / 4) & 0x7ffff) << 5) | destination;
    llvm::support::endian::write32le(instruction, relativeAddress);
}

static Bytes machineCode(Module &module, llvm::TargetMachine &machine, const string &symbol) {
    llvm::SmallVector<char, 0> output;
    llvm::raw_svector_ostream stream(output);
    llvm::legacy::PassManager passes;
    if (machine.addPassesToEmitFile(passes, stream, nullptr, llvm::CodeGenFileType::ObjectFile))
        throw runtime_error("cannot emit native object");
    passes.run(module);
    auto object = checked(llvm::object::ObjectFile::createObjectFile(llvm::MemoryBufferRef(stream.str(), "kernel")));
    string expected = object->isMachO() ? "_" + symbol : symbol;
    for (auto item : object->symbols()) {
        if (checked(item.getName()) != expected || checked(item.getType()) != llvm::object::SymbolRef::ST_Function)
            continue;
        auto section = checked(item.getSection());
        if (section == object->section_end() || !section->isText() || checked(item.getAddress()) != section->getAddress())
            throw Unsupported(symbol + ": expected entry at beginning of code");
        auto code = checked(section->getContents());
        if (code.empty()) throw Unsupported(symbol + ": empty code");
        Bytes image(code.bytes_begin(), code.bytes_end());
        std::map<uint64_t, size_t> offsets;
        for (auto candidate : object->sections()) {
            if (candidate.relocation_begin() == candidate.relocation_end() ||
                (candidate != *section && checked(candidate.getRelocatedSection()) != section))
                continue;
            bool apple = object->isMachO() && object->getArch() == llvm::Triple::aarch64;
            if (!apple && (!object->isELF() || object->getArch() != llvm::Triple::x86_64))
                throw Unsupported(symbol + ": code needs relocation");
            for (const auto &reference : candidate.relocations()) {
                auto target = reference.getSymbol();
                if (target == object->symbol_end() || reference.getOffset() + 4 > code.size())
                    throw Unsupported(symbol + ": unsupported code relocation");
                auto constant = checked(target->getSection());
                if (constant == object->section_end() ||
                    !checked(constant->getName()).starts_with(apple ? "__literal" : ".rodata.cst") ||
                    constant->getAlignment().value() > 16)
                    throw Unsupported(symbol + ": expected local constant pool");
                auto [offset, added] = offsets.try_emplace(constant->getIndex());
                if (added) {
                    auto bytes = checked(constant->getContents());
                    image.resize(llvm::alignTo(image.size(), constant->getAlignment()));
                    offset->second = image.size();
                    image.insert(image.end(), bytes.bytes_begin(), bytes.bytes_end());
                }
                auto address = offset->second + checked(target->getAddress()) - constant->getAddress();
                if (apple) {
                    bindAppleLiteral(image.data() + reference.getOffset(), reference.getType(),
                                     address - reference.getOffset());
                    continue;
                }
                auto [supports, resolve] = llvm::object::getRelocationResolver(*object);
                if (reference.getType() != llvm::ELF::R_X86_64_PC32 || !supports(reference.getType()))
                    throw Unsupported(symbol + ": unsupported code relocation");
                auto displacement = llvm::object::resolveRelocation(resolve, reference, address, 0);
                llvm::support::endian::write32le(image.data() + reference.getOffset(), displacement);
            }
        }
        return image;
    }
    throw Unsupported("missing entry " + symbol);
}

MachineCode generate(const Kernel &kernel, bool emit, Diagnostics &diagnostics) {
    static const llvm::Triple triple(llvm::sys::getDefaultTargetTriple());
    static const auto *target = [] {
        llvm::InitializeNativeTarget();
        llvm::InitializeNativeTargetAsmPrinter();
        string error;
        auto native = llvm::TargetRegistry::lookupTarget(triple, error);
        if (!native) throw runtime_error(error);
        return native;
    }();
    std::unique_ptr<llvm::TargetMachine> machine(target->createTargetMachine(
        triple, "generic", "", llvm::TargetOptions(), llvm::Reloc::PIC_, std::nullopt, llvm::CodeGenOptLevel::Aggressive));
    llvm::LLVMContext context;
    Module module(kernel.name, context);
    module.setTargetTriple(triple);
    module.setDataLayout(machine->createDataLayout());
    LiteralPool literals;
    auto entry = buildModule(module, kernel, diagnostics, literals);
    entry->addFnAttr("no-jump-tables", "true");
    optimize(module, *machine);
    if (proveAssignments(module, *entry, kernel)) optimize(module, *machine);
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
