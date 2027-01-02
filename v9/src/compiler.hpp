#pragma once

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <kvlang/layout.h>
#include <kvlang/v9.h>
#include <kvspace/kvspace.h>
#include <set>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

namespace v9 {
using std::runtime_error;
using std::string;
using std::to_string;
using std::vector;
using Bytes = vector<uint8_t>;
using Coordinate = std::pair<uint32_t, int32_t>;

enum class Measurement { None, Bytes, PackedBits, BitsToBytes };

struct Operand {
    string name;
    string type;
    uint64_t bits = 0;
    string characters = {}, field = {};
    std::optional<uint64_t> memberIndex = {};
    Measurement measurement = Measurement::None;
    uint8_t scalarView = 0;
    std::optional<uint64_t> requiredSize = {};
    bool isMember() const { return memberIndex || !field.empty(); }
    bool operator==(const Operand &) const = default;
};

inline bool numericConversion(const string &name) {
    return name == "_int64" || name == "_float64";
}

inline bool arrayRead(const string &name) {
    return name == "ndarray/_at" || name == "ndarray/_numel" || name == "ndarray/_shape";
}

inline bool utf32Literal(const Operand &value) {
    return value.name.empty() && value.type.starts_with('[') && value.type.ends_with("]char/utf32");
}

inline bool utf32Pair(const string &name) {
    return name == "string/_cmp" || name == "string/_find";
}

inline constexpr auto allocateArrayOutput = "kvspace.array.allocate";
inline constexpr auto structureFieldLookup = "kvspace.structure.field";
inline constexpr auto integerMemberAddress = "kvspace.integer.address";
inline constexpr auto integerMemberLookup = "kvspace.integer.member";
inline constexpr auto integerMemberStore = "kvspace.integer.store";

using MemberIndex = std::variant<uint64_t, string>;
struct MemberWrite {
    MemberIndex key;
    vector<MemberIndex> sources;
};

struct Instruction {
    string target;
    uint32_t line = 0, column = 0;
    bool function = false, variadic = false;
    uint8_t bindingFlags = 0;
    string implementation;
    std::optional<MemberWrite> memberWrite;
    vector<uint32_t> dimensions;
    vector<Operand> reads, writes;
    vector<uint32_t> successors;

    bool changesLangtype() const { return !function && target == "xvalue/_setlangtype"; }

    bool utf32Access() const {
        return utf32Pair(target) || target == "string/_char" || target == "string/_ord" || target == "string/_len" ||
               target == "string/_slice" || (target == "_copy" && reads.size() == 1 &&
               (reads.front().type == "[]char/utf32" || utf32Literal(reads.front())));
    }
};

struct Finding {
    string location, message;
};

struct LeafReturn {
    vector<uint32_t> guard, result;
    uint32_t branch = 0;
    bool first = true;
};

struct Function {
    string name;
    int64_t ctime;
    uint32_t entry = 1;
    bool loopCandidate = false, requiresArtifact = false;
    vector<Operand> inputs, outputs;
    std::map<string, Operand> localGroups;
    std::map<uint32_t, Instruction> rows;
    std::set<string> optional, outputsNeedingInitialValues, conditionalWrites, conditionalLocals, recovery, exactInputs;
    std::set<Coordinate> unprovenReads;
    std::map<string, uint32_t> unprovenWrites;
    bool writesElements = false, traceTail = false, writesAtReturn = false;
    size_t outputCount() const { return outputs.size() - recovery.size(); }
    const Operand *outputGroup(const string &name) const;
    const Operand &bindingSlot(const Operand &value) const;
    std::set<uint32_t> tail;
    vector<Finding> retained;
    std::map<uint32_t, vector<string>> continuations;
    std::map<string, uint64_t> frameLocals;
    std::map<string, std::map<uint8_t, uint64_t>> localTypeCoordinates;
    uint32_t localWords = 0;
    uint16_t frameWords = 0, depthInput = 0;
    LeafReturn leaf;
};

struct ImplementationSources {
    string main;
    std::map<string, string> files;
    std::array<uint8_t, 32> digest;
};

struct Implementation {
    string name, result;
    const ImplementationSources &source;
    vector<string> inputs;
    vector<bool> unions;
    bool unionResult = false;
};

struct Kernel {
    string name;
    string artifact() const;
    std::deque<Function> functions;
    vector<Implementation> implementations;
    vector<std::pair<string, int64_t>> sources;
    std::map<string, string> typeParents;
    std::set<uint32_t> exits;
    bool region() const { return !exits.empty(); }
    size_t originalRows(const Function &function) const {
        return function.rows.size() - (&function == &functions.front() ? exits.size() : 0);
    }
    bool standalone() const { return functions.empty(); }
};

struct MachineCode {
    string architecture;
    Bytes bytes;
    bool canFail;
    string math;
    bool cacheable = true;
};

struct Diagnostics;

class Library {
    Diagnostics &diagnostics;
    void *space;
    LayoutLibrary *layout;
    kvspace_anchor_t library;
    std::array<uint8_t, 32> compilationDigest(const Kernel &kernel, const uint8_t *wire) const;
    void verifyDependencies(const Kernel &kernel) const;
    using Record = std::pair<string, string>;
    mutable std::map<string, Record> definitions;
    mutable std::map<string, ImplementationSources> sourceTrees;
    struct Parameters {
        kvspace_anchor_t directory;
        std::map<int32_t, Record> columns;
    };
    mutable std::map<string, Parameters> parameters;
    kvspace_anchor_t table(const string &path) const;
    Record read(const kvspace_anchor_t &directory, const void *key, uint64_t length, kvspace_key_format_t format) const;
    Record coordinate(const kvspace_anchor_t &directory, int32_t row, int32_t column) const;
    const Record &parameterRecord(const string &base, int32_t column) const;
    const Record &definition(const string &key) const;
    vector<string> members(const string &directory) const;

  public:
    Library(LayoutLibrary *source, Diagnostics &diagnostics);
    Library(const Library &) = delete;
    Library &operator=(const Library &) = delete;
    vector<string> targets(const string &path, bool functionsOnly) const;
    string implementation(const string &name) const;
    void requireNative(const string &name) const;
    const ImplementationSources &sources(const string &name) const;
    string parameter(const string &base, int32_t column, const Operand *source = nullptr) const;
    bool requiresInitialOutput(const string &base, int32_t column) const;
    string implementationTarget(const string &name) const;
    void bindBuiltin(Kernel &kernel, const string &name) const;
    void bindMeasurement(Kernel &kernel, Operand &operand, const string &declared, Measurement unit) const;
    void checkReadType(Kernel &kernel, Operand &operand, const string &declared) const;
    bool find(const string &key) const;
    const string &fieldType(const string &key) const { return definition(key).first; }
    string text(const string &key, const string &expected = "[]char/utf8") const;
    int64_t ctime(const string &name) const;
    Function function(const string &name) const;
    void verifyPositions(const Function &function) const;
    bool reusable(const Kernel &kernel) const;
    void publish(const Kernel &kernel, const MachineCode &code) const;
};

struct Failure : runtime_error {
    string code, location;
    int column;
    vector<Finding> notes;
    Failure(string message, string code = "invalid-program", string location = {}, int column = 0)
        : runtime_error(message), code(code), location(location), column(column) {}
};

struct Unsupported : Failure {
    explicit Unsupported(string message, string location = {}, string code = "fusion-blocked")
        : Failure(message, code, location) {}
};

enum class Explanation { Error, PartialFusion, Blocked };

struct Diagnostics {
    const KVLangV9Compiler *client = nullptr;
    bool json = false, passed = false, missed = false, warningsAsErrors = false, failed = false;
    std::set<string> disabled, promoted;
    std::map<string, string> sourceLocations;
    std::map<string, int64_t> times;
    bool statistics = false, warned = false;
    std::optional<unsigned> recursiveBudget;
    std::map<std::tuple<string, string, string>, unsigned> counts;
    std::map<string, unsigned> outcomes;
    void summary() const;
    void report(string level, const string &code, const string &location, const string &message);
    void explain(const Failure &error, const string &fallback, Explanation reason = Explanation::Error);
};

inline string instructionKey(const string &name, uint32_t row, int column = 0) {
    return "/lib/" + name + "/.text/[" + to_string(row) + "," + to_string(column) + "]";
}
uint8_t scalar(const string &type);
bool localScalar(const Operand &value);
uint8_t argumentMask(const string &type);
uint32_t arrayElementBytes(const string &type);
uint8_t loopInput(const string &type);
bool readView(const string &type);
bool primitive(const string &name);
void lowerRegion(const Library &library, Kernel &region);
vector<Kernel> extractRegions(const Library &library, const Function &function, vector<Finding> &missed, uint32_t requestedHeader);
vector<Kernel> compile(const Library &library, const string &path, Diagnostics &diagnostics, uint32_t requestedHeader);
enum class Action { Check, Publish, EmitLLVM };
vector<Kernel> compileTarget(const Library &library, const string &path, Action action, Diagnostics &diagnostics,
                             uint32_t requestedHeader, const std::optional<string> &selected = {});
MachineCode generate(const Kernel &kernel, bool emit, Diagnostics &diagnostics);
}
