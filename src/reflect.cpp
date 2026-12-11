module spirvto;
import rstd;

using namespace rstd::prelude;
using namespace rstd::literals;
using namespace spirvto;
using rstd::collections::BTreeMap;
using spv::Decoration;
using spv::Op;

struct DecorationInfo {
  Word target, member, kind, value;
};
struct NameInfo {
  Word target, member;
  String value;
};

class Reflector {
  const Module &module;
  slice<Instruction> instructions;
  Vec<DecorationInfo> decorations;
  Vec<NameInfo> names;
  Error error{ErrorKind::InvalidHeader, 0};
  bool failed = false;
  Word context = 0;

  auto fail(ErrorKind kind, Word offset) -> bool {
    if (!failed)
      error = {kind, offset ? offset : context};
    failed = true;
    return false;
  }
  auto get(Word id) -> const Instruction * {
    const auto *definition = module.definition(id);
    if (!definition)
      fail(ErrorKind::InvalidId, 0);
    return definition;
  }
  auto value(const Instruction &i, Word index) -> Word {
    if (index >= i.count) {
      fail(ErrorKind::InvalidOperand, i.offset);
      return 0;
    }
    return i.value(index);
  }
  auto string(const Instruction &i, Word &cursor) -> String {
    Vec<u8> bytes;
    bool terminated = false;
    while (cursor < i.count && !terminated) {
      Word part = i.value(cursor++);
      for (Word shift = 0; shift < 32; shift += 8) {
        auto byte = (part >> shift) & 255;
        if (byte == 0) {
          terminated = true;
          break;
        }
        bytes.push(u8(byte));
      }
    }
    if (!terminated) {
      fail(ErrorKind::InvalidString, cursor);
      return {};
    }
    auto text = String::from_utf8(rstd::move(bytes));
    if (text.is_err()) {
      fail(ErrorKind::InvalidString, cursor);
      return {};
    }
    return rstd::move(text).unwrap();
  }
  auto decoration(Word id, Decoration kind, Word member = 0xffffffffu) const
      -> Option<Word> {
    for (const auto &d : decorations)
      if (d.target == id && d.member == member &&
          d.kind == static_cast<Word>(kind))
        return Some(Word(d.value));
    return None<Word>();
  }
  auto name(Word id, Word member = 0xffffffffu) const -> String {
    for (const auto &n : names)
      if (n.target == id && n.member == member)
        return n.value.clone();
    return {};
  }
  auto constant(Word id) -> Word {
    auto n = get(id);
    if (!n)
      return 0;
    context = n->offset;
    if (n->op != Op::Constant) {
      fail(ErrorKind::UnsupportedConstant, n->offset);
      return 0;
    }
    auto type = get(n->type);
    if (!type || type->op != Op::TypeInt || value(*type, 2) != 32 ||
        n->count != 4) {
      fail(ErrorKind::UnsupportedConstant, n->offset);
      return 0;
    }
    return value(*n, 3);
  }
  auto multiply(Word a, Word b) -> Word {
    if (b && a > 0xffffffffu / b) {
      fail(ErrorKind::Overflow, 0);
      return 0;
    }
    return a * b;
  }
  auto add(Word a, Word b) -> Word {
    if (a > 0xffffffffu - b) {
      fail(ErrorKind::Overflow, 0);
      return 0;
    }
    return a + b;
  }
  auto numeric(Word id, Word depth = 0) -> NumericType {
    NumericType result;
    if (depth > 64) {
      fail(ErrorKind::RecursiveType, 0);
      return result;
    }
    auto n = get(id);
    if (!n)
      return result;
    switch (n->op) {
    case Op::TypeBool:
      result.scalar_kind = ScalarKind::Boolean;
      result.scalar_width = 32;
      break;
    case Op::TypeInt:
      result.scalar_kind = value(*n, 3) ? ScalarKind::SignedInteger
                                        : ScalarKind::UnsignedInteger;
      result.scalar_width = value(*n, 2);
      break;
    case Op::TypeFloat:
      result.scalar_kind = ScalarKind::Float;
      result.scalar_width = value(*n, 2);
      break;
    case Op::TypeVector:
      result = numeric(value(*n, 2), depth + 1);
      result.vector_components = value(*n, 3);
      break;
    case Op::TypeMatrix:
      result = numeric(value(*n, 2), depth + 1);
      result.matrix_rows = result.vector_components;
      result.matrix_columns = value(*n, 3);
      break;
    default:
      fail(ErrorKind::UnsupportedType, n->offset);
      break;
    }
    if (result.scalar_kind != ScalarKind::Boolean && result.scalar_width != 8 &&
        result.scalar_width != 16 && result.scalar_width != 32 &&
        result.scalar_width != 64)
      fail(ErrorKind::UnsupportedType, n->offset);
    if (!result.vector_components || result.vector_components > 4 ||
        result.matrix_columns > 4)
      fail(ErrorKind::UnsupportedType, n->offset);
    return result;
  }
  auto image_type(const Instruction &image) -> Option<ImageType> {
    if (image.op != Op::TypeImage) {
      fail(ErrorKind::UnsupportedType, image.offset);
      return None();
    }
    const Word sampled_id = value(image, 2);
    const auto *sampled = get(sampled_id);
    if (!sampled)
      return None();
    return Some(ImageType{
        .dimension = static_cast<spv::Dim>(value(image, 3)),
        .depth = value(image, 4),
        .arrayed = value(image, 5) != 0,
        .multisampled = value(image, 6) != 0,
        .sampled = value(image, 7),
        .format = static_cast<spv::ImageFormat>(value(image, 8)),
        .sampled_type =
            sampled->op == Op::TypeVoid ? NumericType{} : numeric(sampled_id),
    });
  }
  auto block(Word id, Word owner, Word member, Word depth = 0)
      -> BlockVariable {
    BlockVariable out;
    out.name = name(owner, member);
    if (depth > 64) {
      fail(ErrorKind::RecursiveType, 0);
      return out;
    }
    auto n = get(id);
    if (!n)
      return out;
    context = n->offset;
    if (member != 0xffffffffu) {
      auto offset = decoration(owner, Decoration::Offset, member);
      if (offset.is_none()) {
        fail(ErrorKind::MissingDecoration, n->offset);
        return out;
      }
      out.offset = *offset;
    }
    if (n->op == Op::TypeArray) {
      out = block(value(*n, 2), owner, member, depth + 1);
      auto stride = decoration(id, Decoration::ArrayStride);
      if (stride.is_none()) {
        fail(ErrorKind::MissingDecoration, n->offset);
        return out;
      }
      auto length = constant(value(*n, 3));
      Vec<Word> dimensions;
      dimensions.push(Word(length));
      for (auto d : out.array_dimensions)
        dimensions.push(Word(d));
      out.array_dimensions = rstd::move(dimensions);
      Vec<Word> strides;
      strides.push(Word(*stride));
      for (auto s : out.array_strides)
        strides.push(Word(s));
      out.array_strides = rstd::move(strides);
      out.array_stride = *stride;
      if (!length || *stride < out.size) {
        fail(ErrorKind::InvalidOperand, n->offset);
        return out;
      }
      out.size = add(multiply(length - 1, *stride), out.size);
    } else if (n->op == Op::TypeStruct) {
      Word extent = 0;
      for (Word j = 2; j < n->count; ++j) {
        auto child = block(value(*n, j), id, j - 2, depth + 1);
        auto end = add(child.offset, child.size);
        if (end > extent)
          extent = end;
        out.members.push(rstd::move(child));
      }
      out.size = extent;
    } else {
      out.numeric = numeric(id);
      if (out.numeric.matrix_columns) {
        auto stride = decoration(owner, Decoration::MatrixStride, member);
        const bool row =
            decoration(owner, Decoration::RowMajor, member).is_some();
        const bool column =
            decoration(owner, Decoration::ColMajor, member).is_some();
        if (stride.is_none() || row == column) {
          fail(ErrorKind::MissingDecoration, n->offset);
          return out;
        }
        out.matrix_major = row ? MatrixMajor::Row : MatrixMajor::Column;
        out.matrix_stride = *stride;
        const Word major =
            row ? out.numeric.matrix_rows : out.numeric.matrix_columns;
        const Word minor =
            row ? out.numeric.matrix_columns : out.numeric.matrix_rows;
        const Word vector_size = multiply(out.numeric.scalar_width / 8, minor);
        if (!major || *stride < vector_size) {
          fail(ErrorKind::InvalidOperand, n->offset);
          return out;
        }
        out.size = add(multiply(*stride, major - 1), vector_size);
      } else
        out.size = multiply(out.numeric.scalar_width / 8,
                            out.numeric.vector_components);
    }
    return out;
  }
  auto interface(Word id, Word owner, Word member = 0xffffffffu, Word depth = 0)
      -> InterfaceVariable {
    InterfaceVariable out;
    out.name = name(owner, member);
    out.location =
        decoration(owner, Decoration::Location, member).unwrap_or(0xffffffffu);
    out.component =
        decoration(owner, Decoration::Component, member).unwrap_or(0);
    out.built_in = decoration(owner, Decoration::BuiltIn, member).is_some();
    out.flat = decoration(owner, Decoration::Flat, member).is_some();
    out.no_perspective =
        decoration(owner, Decoration::NoPerspective, member).is_some();
    if (depth > 64) {
      fail(ErrorKind::RecursiveType, 0);
      return out;
    }
    auto n = get(id);
    if (!n)
      return out;
    if (n->op == Op::TypeArray) {
      out = interface(value(*n, 2), owner, member, depth + 1);
      Vec<Word> dims;
      dims.push(constant(value(*n, 3)));
      for (auto d : out.array_dimensions)
        dims.push(Word(d));
      out.array_dimensions = rstd::move(dims);
    } else if (n->op == Op::TypeStruct) {
      for (Word j = 2; j < n->count; ++j)
        out.members.push(interface(value(*n, j), id, j - 2, depth + 1));
    } else
      out.numeric = numeric(id);
    return out;
  }
  auto collect_metadata() -> bool {
    for (const auto &i : instructions) {
      if (i.erased)
        continue;
      if (i.op == Op::Name || i.op == Op::MemberName) {
        const Word member = i.op == Op::Name ? 0xffffffffu : value(i, 2);
        Word start = i.op == Op::Name ? 2 : 3;
        names.push(NameInfo{value(i, 1), member, string(i, start)});
      }
      if (i.op == Op::Decorate || i.op == Op::MemberDecorate) {
        const Word index = i.op == Op::Decorate ? 2 : 3;
        const Word target = value(i, 1);
        const Word member = index == 2 ? 0xffffffffu : value(i, 2);
        const Word kind = value(i, index);
        if (kind == Word(Decoration::MatrixStride) &&
            decoration(target, Decoration::MatrixStride, member).is_some())
          return fail(ErrorKind::InvalidOperand, i.offset);
        decorations.push({target, member, kind,
                          i.count > index + 1 ? value(i, index + 1) : 0});
      }
      if (i.op == Op::GroupDecorate || i.op == Op::GroupMemberDecorate ||
          i.op == Op::DecorateId)
        return fail(ErrorKind::UnsupportedDecoration, i.offset);
    }
    return !failed;
  }

public:
  explicit Reflector(const Module &module)
      : module(module), instructions(module.instructions()) {}
  auto run(ref<str> requested) -> Result<Reflection, Error> {
    if (!collect_metadata())
      return Err(error);
    Reflection out;
    const Instruction *entry = nullptr;
    Word interfaces = 0;
    for (const auto &i : instructions)
      if (!i.erased && i.op == Op::EntryPoint) {
        ++out.entry_point_count;
        if (entry)
          continue;
        Word cursor = 3;
        auto text = string(i, cursor);
        if (requested.is_empty() || text.as_str() == requested) {
          entry = &i;
          interfaces = cursor;
          out.entry_point = rstd::move(text);
        }
      }
    if (!entry)
      return Err(Error{ErrorKind::MissingEntryPoint, 0});
    const Word entry_function = value(*entry, 2);
    out.execution_model = static_cast<spv::ExecutionModel>(value(*entry, 1));
    Vec<Word> pending;
    BTreeMap<u32, bool> used;
    pending.push(Word(entry_function));
    for (usize p{}; p < pending.len(); ++p) {
      Word id = pending[p];
      if (used.get(u32(id)).is_some())
        continue;
      (void)used.insert(u32(id), true);
      auto n = get(id);
      if (!n)
        return Err(error);
      for (auto ref : n->ids)
        pending.push(Word(ref));
      if (n->op == Op::Function)
        for (const auto &i : instructions)
          if (!i.erased && i.function == id)
            for (auto ref : i.ids)
              pending.push(Word(ref));
    }
    for (Word p = interfaces; p < entry->count; ++p) {
      auto n = get(value(*entry, p));
      if (!n || n->op != Op::Variable)
        return Err(Error{ErrorKind::InvalidId, p});
      const auto storage = static_cast<spv::StorageClass>(value(*n, 3));
      if (storage != spv::StorageClass::Input &&
          storage != spv::StorageClass::Output)
        continue;
      auto type = get(n->type);
      if (!type || type->op != Op::TypePointer)
        return Err(Error{ErrorKind::UnsupportedType, p});
      auto variable = interface(value(*type, 3), n->result);
      if (storage == spv::StorageClass::Input)
        out.inputs.push(rstd::move(variable));
      else
        out.outputs.push(rstd::move(variable));
    }
    for (const auto &n : instructions) {
      if (n.erased)
        continue;
      if ((n.op == Op::ExecutionMode || n.op == Op::ExecutionModeId) &&
          value(n, 1) == entry_function)
        out.execution_modes.push(static_cast<spv::ExecutionMode>(value(n, 2)));
      if (n.op == Op::Variable && !n.function) {
        auto storage = static_cast<spv::StorageClass>(value(n, 3));
        if (storage != spv::StorageClass::UniformConstant &&
            storage != spv::StorageClass::Uniform &&
            storage != spv::StorageClass::StorageBuffer &&
            storage != spv::StorageClass::PushConstant)
          continue;
        auto pointer = get(n.type);
        if (!pointer || pointer->op != Op::TypePointer)
          return Err(Error{ErrorKind::UnsupportedType, n.offset});
        Word id = value(*pointer, 3);
        if (storage == spv::StorageClass::PushConstant) {
          if (used.get(u32(n.result)).is_some())
            out.push_constants.push(block(id, n.result, 0xffffffffu));
          continue;
        }
        DescriptorBinding b;
        b.id = n.result;
        b.name = name(n.result);
        b.accessed = used.get(u32(n.result)).is_some();
        auto set = decoration(n.result, Decoration::DescriptorSet);
        auto binding = decoration(n.result, Decoration::Binding);
        if (set.is_none() || binding.is_none())
          return Err(Error{ErrorKind::MissingDecoration, n.offset});
        b.set = *set;
        b.binding = *binding;
        auto t = get(id);
        Word array_depth = 0;
        while (t && t->op == Op::TypeArray && array_depth++ < 64) {
          const Word length = constant(value(*t, 3));
          b.array_dimensions.push(Word(length));
          b.count = multiply(b.count, length);
          id = value(*t, 2);
          t = get(id);
        }
        if (!t)
          return Err(error);
        b.type_name = name(id);
        switch (t->op) {
        case Op::TypeSampler:
          b.type = DescriptorType::Sampler;
          break;
        case Op::TypeSampledImage: {
          b.type = DescriptorType::CombinedImageSampler;
          if (const auto *image = get(value(*t, 2)))
            b.image = image_type(*image);
          break;
        }
        case Op::TypeImage: {
          b.image = image_type(*t);
          if (!b.image)
            return Err(error);
          const auto dim = b.image->dimension;
          const Word sampled = b.image->sampled;
          if (dim == spv::Dim::SubpassData)
            b.type = DescriptorType::InputAttachment;
          else if (sampled != 1 && sampled != 2)
            return Err(Error{ErrorKind::UnsupportedType, t->offset});
          else if (dim == spv::Dim::Buffer)
            b.type = sampled == 1 ? DescriptorType::UniformTexelBuffer
                                  : DescriptorType::StorageTexelBuffer;
          else
            b.type = sampled == 1 ? DescriptorType::SampledImage
                                  : DescriptorType::StorageImage;
          break;
        }
        case Op::TypeStruct:
          if (storage == spv::StorageClass::StorageBuffer ||
              decoration(id, Decoration::BufferBlock).is_some())
            b.type = DescriptorType::StorageBuffer;
          else if (storage == spv::StorageClass::Uniform &&
                   decoration(id, Decoration::Block).is_some())
            b.type = DescriptorType::UniformBuffer;
          else
            return Err(Error{ErrorKind::UnsupportedType, t->offset});
          b.block = block(id, n.result, 0xffffffffu);
          break;
        case Op::TypeAccelerationStructureKHR:
          b.type = DescriptorType::AccelerationStructure;
          break;
        default:
          return Err(Error{ErrorKind::UnsupportedType, t->offset});
        }
        out.bindings.push(rstd::move(b));
      }
    }
    if (failed)
      return Err(error);
    return Ok(rstd::move(out));
  }
};

auto spirvto::reflect(slice<Word> code, ref<str> entry_point)
    -> Result<Reflection, Error> {
  auto parsed = Module::parse(code);
  if (parsed.is_err())
    return Err(parsed.unwrap_err());
  return reflect(parsed.unwrap(), entry_point);
}
auto spirvto::reflect(slice<Word> code) -> Result<Reflection, Error> {
  return reflect(code, ""_str);
}

auto spirvto::reflect(const Module &module, ref<str> entry_point)
    -> Result<Reflection, Error> {
  return Reflector(module).run(entry_point);
}
auto spirvto::reflect(const Module &module) -> Result<Reflection, Error> {
  return reflect(module, ""_str);
}
