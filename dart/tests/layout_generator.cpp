// Minimal stand-ins for the pinned Blutter types used by layout_writer.inc.
// Keeping this generator separate lets the host suite compile and consume a
// header emitted by the real writer without a Dart snapshot or Blutter build.

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <ostream>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dart {

constexpr uint32_t kCompressedWordSize = 4;
constexpr uint32_t kNumPredefinedCids = 1;
constexpr uint32_t kNullCid = 40;
constexpr uint32_t kArrayCid = 41;
constexpr uint32_t kImmutableArrayCid = 42;
constexpr uint32_t kGrowableObjectArrayCid = 43;
constexpr uint32_t kMapCid = 44;
constexpr uint32_t kConstMapCid = 45;

struct Field {
    int type_kind{};
    int type() const { return type_kind; }
    static Field Handle(Field* pointer) { return *pointer; }
};

struct AbstractType {
    int kind{};
    static AbstractType Handle(int value) { return AbstractType{value}; }
    bool IsIntType() const { return kind == 1; }
    bool IsDoubleType() const { return kind == 2; }
};

struct Array {
    static constexpr uint32_t length_offset() { return 8; }
    static constexpr uint32_t data_offset() { return 16; }
};

struct GrowableObjectArray {
    static constexpr uint32_t length_offset() { return 8; }
    static constexpr uint32_t data_offset() { return 12; }
};

struct LinkedHashBase {
    static constexpr uint32_t data_offset() { return 8; }
    static constexpr uint32_t used_data_offset() { return 12; }
    static constexpr uint32_t deleted_keys_offset() { return 16; }
};

struct UntaggedObject {
    struct CanonicalBit {
        static constexpr uint32_t mask_in_place() { return 2; }
    };
};

}  // namespace dart

class DartField {
public:
    DartField(std::string name, uint32_t offset, dart::Field* type,
              bool is_static = false, bool is_late = false,
              bool is_final = false, bool is_const = false)
        : name_(std::move(name)), offset_(offset), type_(type), is_static_(is_static),
          is_late_(is_late), is_final_(is_final), is_const_(is_const) {}

    dart::Field* Ptr() const { return type_; }
    const std::string& Name() const { return name_; }
    uint32_t Offset() const { return offset_; }
    bool IsStatic() const { return is_static_; }
    bool IsLate() const { return is_late_; }
    bool IsFinal() const { return is_final_; }
    bool IsConst() const { return is_const_; }

private:
    std::string name_;
    uint32_t offset_;
    dart::Field* type_;
    bool is_static_;
    bool is_late_;
    bool is_final_;
    bool is_const_;
};

class DartClass {
public:
    struct Bits {
        std::vector<bool> bits;
        bool Get(size_t index) const { return index < bits.size() && bits[index]; }
    };

    DartClass(uint32_t id, int32_t size, DartClass* parent, Bits bitmap)
        : id_(id), size_(size), parent_(parent), bitmap_(std::move(bitmap)) {}

    uint32_t Id() const { return id_; }
    int32_t Size() const { return size_; }
    bool IsTopClass() const { return false; }
    DartClass* Parent() const { return parent_; }
    int32_t TypeArgumentsOffset() const { return -1; }
    const Bits& UnboxedFieldsBitmap() const { return bitmap_; }
    std::vector<DartField*>& Fields() { return fields_; }

private:
    uint32_t id_;
    int32_t size_;
    DartClass* parent_;
    Bits bitmap_;
    std::vector<DartField*> fields_;
};

#include "../tools/blutter/layout_writer.inc"

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    dart::Field tagged{0};
    dart::Field integer{1};
    dart::Field floating{2};

    DartClass::Bits base_bits;
    base_bits.bits.resize(8);
    base_bits.bits[4] = true;
    base_bits.bits[5] = true;
    base_bits.bits[6] = true;
    base_bits.bits[7] = true;

    DartClass base(100, 32, nullptr, base_bits);
    base.Fields() = {
        new DartField("count", 8, &tagged),
        new DartField("fixed", 12, &tagged, false, false, true),
        new DartField("total", 16, &integer),
        new DartField("ratio", 24, &floating),
    };
    DartClass child(110, 48, &base, DartClass::Bits{});
    child.Fields() = {
        new DartField("child", 32, &tagged),
    };

    try {
        write_puredart_layout({&base, &child}, std::filesystem::path(argv[1]), {});
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
    return 0;
}
