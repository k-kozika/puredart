#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <initializer_list>
#include <iostream>
#include <map>
#include <regex>
#include <set>

#include "purehermes/bytecode.h"
#include "purehermes/metadata.h"

namespace {

bool reserved_cpp_name(const std::string& name) {
    static const std::set<std::string> keywords = {
        "alignas", "alignof", "and", "and_eq", "asm", "atomic_cancel", "atomic_commit",
        "atomic_noexcept", "auto", "bitand", "bitor", "bool", "break", "case", "catch",
        "char", "char8_t", "char16_t", "char32_t", "class", "compl", "concept", "const",
        "consteval", "constexpr", "constinit", "const_cast", "continue", "co_await",
        "co_return", "co_yield", "decltype", "default", "delete", "do", "double",
        "dynamic_cast", "else", "enum", "explicit", "export", "extern", "false", "float",
        "for", "friend", "goto", "if", "import", "inline", "int", "long", "module",
        "mutable", "namespace", "new", "noexcept", "not", "not_eq", "nullptr", "operator",
        "or", "or_eq", "private", "protected", "public", "reflexpr", "register",
        "reinterpret_cast", "requires", "return", "short", "signed", "sizeof", "static",
        "static_assert", "static_cast", "struct", "switch", "synchronized", "template",
        "this", "thread_local", "throw", "true", "try", "typedef", "typeid", "typename",
        "union", "unsigned", "using", "virtual", "void", "volatile", "wchar_t", "while",
        "xor", "xor_eq",
    };
    if (keywords.count(name) || name.find("__") != std::string::npos) return true;
    return name.size() > 1 && name[0] == '_' && name[1] >= 'A' && name[1] <= 'Z';
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2)
            throw std::runtime_error(
                "usage: purehermes-meta bundle.hbc [--emit metadata.h | "
                "--emit-metadata metadata.h] (--function ID|--function-name NAME|"
                "--string ID|--string-value TEXT) --alias NAME ... [--properties]");
        auto b = purehermes::Bundle::read_file(argv[1]);
        struct Selection {
            bool function;
            uint32_t id;
            std::string alias;
        };
        std::vector<Selection> selections;
        std::string output, metadata_output, pending_alias;
        bool properties = false;
        for (int i = 2; i < argc; ++i) {
            std::string option = argv[i];
            if (option == "--properties") {
                properties = true;
                continue;
            }
            if (i + 1 == argc) throw std::runtime_error("missing option value");
            std::string value = argv[++i];
            if (option == "--emit")
                output = value;
            else if (option == "--emit-metadata")
                metadata_output = value;
            else if (option == "--alias") {
                if (selections.empty())
                    pending_alias = value;
                else {
                    if (!selections.back().alias.empty())
                        throw std::runtime_error("duplicate alias for selector");
                    selections.back().alias = value;
                }
            } else if (option == "--function" || option == "--string" ||
                       option == "--function-name" || option == "--string-value") {
                uint32_t id = 0;
                if (option == "--function-name")
                    id = b.function(value).id;
                else if (option == "--string-value") {
                    size_t matches = 0;
                    for (uint32_t index = 0; index < b.strings().size(); ++index)
                        if (b.strings()[index] == value) {
                            id = index;
                            ++matches;
                        }
                    if (matches != 1)
                        throw std::runtime_error("missing/ambiguous string value; use an ID");
                } else {
                    size_t used = 0;
                    unsigned long parsed = std::stoul(value, &used);
                    if (used != value.size() || parsed > UINT32_MAX)
                        throw std::runtime_error("invalid selector ID");
                    id = uint32_t(parsed);
                }
                const bool function = option == "--function" || option == "--function-name";
                if (function)
                    b.function(id);
                else if (id >= b.strings().size())
                    throw std::runtime_error("invalid string ID");
                selections.push_back({function, id, std::move(pending_alias)});
                pending_alias.clear();
            } else
                throw std::runtime_error("unknown option");
        }
        if (!output.empty() && !metadata_output.empty())
            throw std::runtime_error("--emit and --emit-metadata are mutually exclusive");
        if (properties && metadata_output.empty())
            throw std::runtime_error("--properties requires --emit-metadata");
        auto check_aliases = [&](std::initializer_list<const char*> reserved) {
            std::set<std::string> aliases;
            for (const char* name : reserved) aliases.emplace(name);
            for (const auto& selection : selections)
                if (!std::regex_match(selection.alias, std::regex("[A-Za-z_][A-Za-z0-9_]*")) ||
                    reserved_cpp_name(selection.alias) ||
                    !aliases.insert(selection.alias).second)
                    throw std::runtime_error(
                        "each selector requires a unique non-reserved C++ identifier alias");
        };
        auto check_output = [&](const std::string& path) {
            if (path.empty()) return;
            if (std::filesystem::weakly_canonical(path) ==
                std::filesystem::weakly_canonical(argv[1]))
                throw std::runtime_error("cannot overwrite input HBC");
        };
        if (!output.empty()) {
            if (selections.empty()) throw std::runtime_error("emit requires selectors");
            check_aliases({"bytes", "bundle"});
            check_output(output);
            std::ofstream f(output);
            if (!f) throw std::runtime_error("cannot create metadata header");
            f << "// Generated metadata. The source HBC is unchanged.\n#pragma once\n#include "
                 "<purehermes/purehermes.h>\nnamespace purehermes_generated {\ninline constexpr "
                 "uint8_t bytes[] = {";
            for (size_t i = 0; i < b.bytes().size(); ++i) {
                if (i % 24 == 0) f << '\n';
                f << unsigned(b.bytes()[i]) << ',';
            }
            f << "\n};\ninline purehermes::Bundle bundle(){return "
                 "purehermes::Bundle::read(bytes,sizeof(bytes));}\n";
            for (const auto& selection : selections)
                f << "inline constexpr purehermes::"
                  << (selection.function ? "FunctionSelector" : "StringSelector") << ' '
                  << selection.alias << '{' << selection.id << "};\n";
            f << "}\n";
            if (!f) throw std::runtime_error("metadata write failed");
            return 0;
        }
        if (!metadata_output.empty()) {
            if (selections.empty() && !properties)
                throw std::runtime_error("metadata emit requires selectors or --properties");
            check_aliases({"metadata", "digest", "offsets", "sizes", "returns", "properties",
                           "functions", "strings", "string_data"});
            check_output(metadata_output);
            struct FunctionOut {
                uint32_t id{}, offset{}, size{}, registers{};
                uint8_t kind{}, generator{}, branches{};
                std::vector<uint32_t> returns;
                std::vector<purehermes::MetadataProperty> properties;
            };
            std::map<uint32_t, FunctionOut> functions;
            auto add_function = [&](const purehermes::Function& function) {
                const uint32_t id = function.id;
                if (functions.count(id)) return;
                FunctionOut out;
                out.id = function.id;
                out.offset = function.offset;
                out.size = function.size;
                out.registers = function.registers;
                out.kind = function.kind;
                out.generator = function.generator ? 1 : 0;
                out.branches = purehermes::branches_to_entry(function) ? 1 : 0;
                out.returns = function.returns;
                if (properties)
                    out.properties = purehermes::property_layout(function);
                functions.emplace(id, std::move(out));
            };
            add_function(b.function(0));
            for (const auto& selection : selections)
                if (selection.function) add_function(b.function(selection.id));
            if (properties)
                for (const auto& function : b.functions()) {
                    if (functions.count(function.id)) continue;
                    if (!purehermes::property_layout(function).empty())
                        add_function(function);
                }
            struct StringOut {
                uint32_t id{}, begin{}, length{};
                uint8_t identifier{};
            };
            std::vector<StringOut> strings;
            std::string string_data;
            {
                std::set<uint32_t> ids;
                for (const auto& selection : selections)
                    if (!selection.function) ids.insert(selection.id);
                for (uint32_t id : ids) {
                    const auto& value = b.strings()[id];
                    StringOut out{id, uint32_t(string_data.size()), uint32_t(value.size()),
                                  uint8_t(b.is_identifier(id) ? 1 : 0)};
                    string_data += value;
                    strings.push_back(out);
                }
            }
            std::vector<uint32_t> returns;
            std::vector<purehermes::MetadataProperty> property_pool;
            std::vector<purehermes::MetadataFunction> function_table;
            for (auto& [id, function] : functions) {
                purehermes::MetadataFunction entry{};
                entry.id = id;
                entry.offset = function.offset;
                entry.size = function.size;
                entry.registers = function.registers;
                entry.kind = function.kind;
                entry.generator = function.generator;
                entry.branches_to_entry = function.branches;
                entry.returns_begin = uint32_t(returns.size());
                entry.returns_count = uint32_t(function.returns.size());
                returns.insert(returns.end(), function.returns.begin(), function.returns.end());
                entry.properties_begin = uint32_t(property_pool.size());
                entry.properties_count = uint32_t(function.properties.size());
                property_pool.insert(property_pool.end(), function.properties.begin(),
                                     function.properties.end());
                function_table.push_back(entry);
            }
            const auto digest = purehermes::sha256(b.bytes().data(), b.bytes().size());
            bool has_ret = false;
            uint8_t ret_opcode = 0;
            for (const auto& function : b.functions()) {
                for (const auto& ins : function.instructions)
                    if (ins.name == "Ret") {
                        has_ret = true;
                        ret_opcode = ins.opcode;
                        break;
                    }
                if (has_ret) break;
            }
            std::ofstream f(metadata_output);
            if (!f) throw std::runtime_error("cannot create metadata header");
            f << "// Generated hook metadata. The source HBC is unchanged and not embedded.\n"
                 "#pragma once\n#include <purehermes/purehermes.h>\nnamespace purehermes_generated {\n";
            f << "inline constexpr uint8_t digest[32] = {";
            for (int i = 0; i < 32; ++i) f << unsigned(digest[i]) << ',';
            f << "};\n";
            auto emit_u32 = [&](const char* name, const std::vector<uint32_t>& values) {
                f << "inline constexpr uint32_t " << name << '[' << std::max<size_t>(1, values.size())
                  << "] = {";
                if (values.empty()) {
                    f << '0';
                } else {
                    for (size_t i = 0; i < values.size(); ++i) {
                        if (i % 16 == 0) f << '\n';
                        f << values[i] << ',';
                    }
                }
                f << "};\n";
            };
            std::vector<uint32_t> offsets, sizes;
            offsets.reserve(b.functions().size());
            sizes.reserve(b.functions().size());
            for (const auto& function : b.functions()) {
                offsets.push_back(function.offset);
                sizes.push_back(function.size);
            }
            emit_u32("offsets", offsets);
            emit_u32("sizes", sizes);
            emit_u32("returns", returns);
            f << "inline constexpr purehermes::MetadataProperty properties["
              << std::max<size_t>(1, property_pool.size()) << "] = {\n";
            if (property_pool.empty()) {
                f << "  {0, 0, 0, UINT32_MAX, UINT32_MAX, 0, 0, {0, 0, 0}},\n";
            } else {
                for (const auto& p : property_pool)
                    f << "  {" << p.offset << ", " << p.next_offset << ", " << p.value_index
                      << ", " << p.string_id << ", " << p.key_index << ", " << p.key_operand
                      << ", " << unsigned(p.flags) << ", {0, 0, 0}},\n";
            }
            f << "};\n";
            f << "inline constexpr purehermes::MetadataFunction functions["
              << std::max<size_t>(1, function_table.size()) << "] = {\n";
            if (function_table.empty()) {
                f << "  {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},\n";
            } else {
                for (const auto& e : function_table)
                    f << "  {" << e.id << ", " << e.offset << ", " << e.size << ", "
                      << e.registers << ", " << e.returns_begin << ", " << e.returns_count
                      << ", " << e.properties_begin << ", " << e.properties_count << ", "
                      << unsigned(e.kind) << ", " << unsigned(e.generator) << ", "
                      << unsigned(e.branches_to_entry) << ", 0},\n";
            }
            f << "};\n";
            f << "inline constexpr purehermes::MetadataString strings["
              << std::max<size_t>(1, strings.size()) << "] = {\n";
            if (strings.empty()) {
                f << "  {0, 0, 0, 0, {0, 0, 0}},\n";
            } else {
                for (const auto& s : strings)
                    f << "  {" << s.id << ", " << s.begin << ", " << s.length << ", "
                      << unsigned(s.identifier) << ", {0, 0, 0}},\n";
            }
            f << "};\n";
            // Escape every byte so arbitrary UTF-8 and embedded NULs never
            // require narrowing integer conversions to a narrow char array.
            f << "inline constexpr char string_data["
              << (string_data.empty() ? 1 : string_data.size() + 1) << "] =";
            if (string_data.empty()) {
                f << " \"\";\n";
            } else {
                for (size_t i = 0; i < string_data.size(); ++i) {
                    if (i % 32 == 0) f << "\n    \"";
                    const auto byte = static_cast<unsigned char>(string_data[i]);
                    f << '\\' << char('0' + (byte >> 6)) << char('0' + ((byte >> 3) & 7))
                      << char('0' + (byte & 7));
                    if ((i + 1) % 32 == 0 || i + 1 == string_data.size()) f << '"';
                }
                f << ";\n";
            }
            f << "inline purehermes::Metadata metadata() {\n";
            f << "  purehermes::Metadata m{};\n";
            f << "  m.version = " << b.version() << ";\n";
            f << "  m.length = " << b.bytes().size() << ";\n";
            f << "  for (int i = 0; i < 32; ++i) m.digest[i] = digest[i];\n";
            f << "  m.ret_opcode = " << unsigned(ret_opcode) << ";\n";
            f << "  m.has_ret = " << (has_ret ? 1 : 0) << ";\n";
            f << "  m.properties_complete = " << (properties ? 1 : 0) << ";\n";
            f << "  m.function_count = " << b.functions().size() << ";\n";
            f << "  m.returns = returns; m.returns_count = " << returns.size() << ";\n";
            f << "  m.functions = functions; m.functions_count = " << function_table.size()
              << ";\n";
            f << "  m.properties = properties; m.properties_count = " << property_pool.size()
              << ";\n";
            f << "  m.strings = strings; m.strings_count = " << strings.size() << ";\n";
            f << "  m.string_data = string_data; m.string_data_length = " << string_data.size()
              << ";\n";
            f << "  m.offsets = offsets; m.sizes = sizes;\n";
            f << "  return m;\n}\n";
            for (const auto& selection : selections)
                f << "inline constexpr purehermes::"
                  << (selection.function ? "FunctionSelector" : "StringSelector") << ' '
                  << selection.alias << '{' << selection.id << "};\n";
            f << "}\n";
            if (!f) throw std::runtime_error("metadata write failed");
            return 0;
        }
        std::cout << "HBC " << b.version() << " functions=" << b.functions().size()
                  << " strings=" << b.strings().size() << '\n';
        for (const auto& f : b.functions()) {
            std::cout << f.id << '\t' << f.name << '\t' << f.offset << '\t' << f.size << "\tRet:";
            for (auto r : f.returns) std::cout << ' ' << r;
            std::cout << '\n';
        }
        for (const auto& use : b.string_uses())
            std::cout << "use " << use.string_id << " function=" << use.function_id
                      << " offset=" << use.instruction_offset << '\n';
        for (size_t i = 0; i < b.strings().size(); ++i)
            std::cout << "string " << i << '\t' << std::quoted(b.strings()[i]) << '\n';
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
