#pragma once

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <deque>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace v9 {
using std::runtime_error;
using std::string;
using std::to_string;
using std::vector;
using Bytes = vector<uint8_t>;
using Coordinate = std::pair<uint32_t, int32_t>;

struct Operand {
    string name;
    string type;
    uint64_t bits = 0;
};

struct Instruction {
    string target;
    bool function = false;
    bool variadic = false;
    string implementation;
    vector<uint32_t> dimensions;
    vector<Operand> reads, writes;
    vector<uint32_t> successors;
};

struct InplaceRange {
    string array, begin, end;
    uint32_t capacity = 0;
};

struct Function {
    InplaceRange range;
    string name;
    int64_t ctime;
    uint32_t entry = 1;
    vector<Operand> inputs, outputs;
    std::map<uint32_t, Instruction> rows;
    std::set<uint32_t> tail;
};

struct Implementation {
    string name, source, result;
    vector<string> inputs;
    vector<bool> unions;
};

struct Kernel {
    string name;
    std::deque<Function> functions;
    vector<Implementation> implementations;
    vector<std::pair<string, int64_t>> sources;
    uint32_t exit = 0;
    vector<Coordinate> bindings;
};

struct MachineCode {
    string architecture;
    Bytes bytes;
    bool canFail;
};

class Library {
    void *space;

  public:
    explicit Library(const string &connection);
    Library(const Library &) = delete;
    Library &operator=(const Library &) = delete;
    ~Library();
    const uint8_t *find(const string &key) const;
    std::pair<string, string> read(const string &key) const;
    string text(const string &key, const string &expected = "[]char/utf8") const;
    int64_t ctime(const string &name) const;
    Function function(const string &name) const;
    void publish(const Kernel &kernel, const MachineCode &code) const;
};

struct Unsupported : runtime_error {
    using runtime_error::runtime_error;
};
uint8_t scalar(const string &type);
uint8_t loopInput(const string &type);
bool primitive(const string &name);
vector<Kernel> extractLoops(const Function &function, const string &symbol);
vector<Kernel> compile(const Library &library, const string &path);
MachineCode generate(const Kernel &kernel, bool emit);
string cuda(const Kernel &kernel);
}
