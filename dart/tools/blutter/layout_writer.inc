// Included by the pinned Blutter MetadataWriter in the isolated build tree.
namespace {

const char* layout_storage(DartClass& cls, const DartField& field) {
    const auto offset = field.Offset();
    const auto bitmap = cls.UnboxedFieldsBitmap();
    if (!bitmap.Get(offset / dart::kCompressedWordSize)) return "compressed_tagged";

    // A raw numeric value is not evidence that another instance has the same
    // storage type. Require both an unboxed bitmap entry and a retained type.
    if (field.Ptr() == nullptr || !bitmap.Get(offset / dart::kCompressedWordSize + 1)) return nullptr;
    const auto& typed_field = dart::Field::Handle(field.Ptr());
    const auto& type = dart::AbstractType::Handle(typed_field.type());
    if (type.IsIntType()) return "int64";
    if (type.IsDoubleType()) return "float64";
    return nullptr;
}

void layout_name(std::ostream& out, std::string_view name) {
    out << "std::string_view{\"";
    for (const unsigned char byte : name) {
        // Exactly three octal digits regardless of the next source byte.
        out << '\\' << char('0' + (byte >> 6)) << char('0' + ((byte >> 3) & 7))
            << char('0' + (byte & 7));
    }
    out << "\", " << name.size() << "}";
}

void write_puredart_layout(const std::vector<DartClass*>& app_classes, const std::filesystem::path& path,
                          const std::set<const DartClass*>& selectors) {
    std::map<uint32_t, DartClass*> classes;
    for (auto* cls : app_classes) {
        if (!cls || cls->IsTopClass() || cls->Size() <= 0) continue;
        if (selectors.empty() ? cls->Id() < dart::kNumPredefinedCids
                              : !selectors.contains(cls)) continue;
        for (auto* row = cls; row && row->Size() > 0 && !row->IsTopClass();
             row = row->Parent()) {
            if (!classes.emplace(row->Id(), row).second) break;
        }
    }

    std::ofstream out(path, std::ios::trunc);
    if (!out) throw std::runtime_error("cannot write " + path.string());
    out.exceptions(std::ios::badbit | std::ios::failbit);
    out << "// Generated from the Dart snapshot by Blutter. Do not edit.\n"
           "#pragma once\n#include \"puredart/collections.h\"\n"
           "#include \"puredart/fields.h\"\n\n"
           "namespace puredart::generated {\n";

    std::map<uint32_t, size_t> lengths;
    for (const auto& [cid, cls] : classes) {
        const auto* parent = cls->Parent();
        const auto lower = parent && classes.contains(parent->Id())
            ? static_cast<uint32_t>(parent->Size()) : sizeof(uint32_t);
        std::map<uint32_t, std::pair<const DartField*, const char*>> fields;
        for (const auto* field : cls->Fields()) {
            const auto offset = field->Offset();
            if (field->IsStatic() || field->IsLate() || offset < lower ||
                offset % 4 || offset == static_cast<uint32_t>(cls->TypeArgumentsOffset())) continue;
            const char* kind = layout_storage(*cls, *field);
            if (!kind) continue;
            const auto width = std::string_view(kind) == "compressed_tagged" ? 4u : 8u;
            if (offset > static_cast<uint32_t>(cls->Size()) ||
                width > static_cast<uint32_t>(cls->Size()) - offset) continue;
            fields.emplace(offset, std::pair{field, kind});
        }
        size_t count = 0;
        uint32_t end = static_cast<uint32_t>(lower);
        std::set<std::string_view> names;
        for (const auto& [offset, record] : fields) {
            const auto& [field, kind] = record;
            if (offset < end || (!field->Name().empty() && !names.insert(field->Name()).second))
                continue;
            if (count++ == 0) out << "inline constexpr vm::InstanceField fields_" << cid << "[] = {\n";
            out << "    {";
            layout_name(out, field->Name());
            const bool writable = field->Ptr() != nullptr && !field->IsFinal() && !field->IsConst();
            out << ", " << offset << ", vm::FieldStorage::" << kind
                << ", " << (writable ? "true" : "false") << "},\n";
            end = offset + (std::string_view(kind) == "compressed_tagged" ? 4u : 8u);
        }
        if (count) out << "};\n";
        lengths.emplace(cid, count);
    }

    if (!classes.empty()) {
        out << "inline constexpr vm::ClassFields classes[] = {\n";
        for (const auto& [cid, cls] : classes) {
            const auto* parent = cls->Parent();
            const auto pcid = parent && classes.contains(parent->Id()) ? parent->Id() : 0;
            const auto count = lengths.at(cid);
            out << "    {" << cid << ", " << pcid << ", " << cls->Size() << ", ";
            if (count) out << "fields_" << cid;
            else out << "nullptr";
            out << ", " << count << "},\n";
        }
        out << "};\n";
    }
    out << "inline constexpr vm::FieldMetadata field_metadata{2, "
        << (classes.empty() ? "nullptr" : "classes") << ", " << classes.size()
        << ", " << dart::UntaggedObject::CanonicalBit::mask_in_place() << "};\n";
#ifndef OLD_MAP_SET_NAME
    out << "inline constexpr vm::CollectionLayout collection_layout{\n"
           "    2, " << dart::kNullCid << ",\n    {"
        << dart::kArrayCid << ", " << dart::kImmutableArrayCid << ", "
        << dart::kGrowableObjectArrayCid << ", " << dart::Array::length_offset() << ", "
        << dart::Array::data_offset() << ", " << dart::GrowableObjectArray::length_offset()
        << ", " << dart::GrowableObjectArray::data_offset() << "},\n    {"
        << dart::kMapCid << ", " << dart::kConstMapCid << ", " << dart::LinkedHashBase::data_offset()
        << ", " << dart::LinkedHashBase::used_data_offset() << ", "
        << dart::LinkedHashBase::deleted_keys_offset() << "},\n    "
        << dart::UntaggedObject::CanonicalBit::mask_in_place() << "\n};\n";
#endif
    out << "}  // namespace puredart::generated\n";
    out.close();
}

}  // namespace
