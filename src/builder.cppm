export module spirvto:builder;
import rstd;
export import :module;

using namespace rstd::prelude;

export namespace spirvto {
struct Id {
  uint32_t value = 0;
  auto operator==(const Id &) const -> bool = default;
};
inline auto word(Id id) -> uint32_t { return id.value; }
inline auto word(uint32_t value) -> uint32_t { return value; }
template <typename E>
  requires(rstd::mtp::is_enum<E>)
inline auto word(E value) -> uint32_t {
  return uint32_t(value);
}
template <typename... T> auto words(T... values) -> Vec<uint32_t> {
  Vec<uint32_t> result;
  (result.push(word(values)), ...);
  return result;
}
enum class Section : uint32_t {
  Capabilities,
  Extensions,
  Imports,
  MemoryModel,
  EntryPoints,
  ExecutionModes,
  DebugSource,
  Debug,
  DebugProcessed,
  Annotations,
  Declarations,
  Globals,
  Functions,
  Count
};
enum class BuildErrorKind {
  InvalidVersion,
  InvalidSection,
  UnknownInstruction,
  InstructionTooLong,
  InvalidResult,
  InvalidString,
  InvalidConstant,
  IdOverflow,
  InvalidModule
};
struct BuildError {
  BuildErrorKind kind;
  spv::Op opcode;
  Error module_error{ErrorKind::InvalidHeader, 0};
};
struct ModuleOptions {
  uint32_t version = spv::Version;
  uint32_t generator = 0;
};
class Builder {
  struct Declaration {
    spv::Op opcode;
    Vec<uint32_t> operands;
    Id id;
  };
  ModuleOptions options_;
  uint32_t next_ = 1;
  array<Vec<uint32_t>, size_t(Section::Count)> sections_;
  Vec<Declaration> declarations_;
  rstd::collections::BTreeMap<u32, bool> signed_integers_;
  Option<BuildError> error_;

  void fail(BuildErrorKind kind, spv::Op opcode = spv::Op::Nop) {
    if (error_.is_none())
      error_ = Some(BuildError{kind, opcode});
  }
  auto insert_result(spv::Op opcode, Id result, slice<uint32_t> operands)
      -> Vec<uint32_t> {
    Vec<uint32_t> body;
    const auto *info = instruction_info(opcode);
    if (!info) {
      fail(BuildErrorKind::UnknownInstruction, opcode);
      return body;
    }
    if (info->result == absent_operand ||
        info->result > operands.len().to_primitive()) {
      fail(BuildErrorKind::InvalidResult, opcode);
      return body;
    }
    for (usize i{}; i <= operands.len(); ++i) {
      if (i == usize(info->result))
        body.push(uint32_t(result.value));
      if (i < operands.len())
        body.push(uint32_t(operands[i]));
    }
    return body;
  }
  auto append_string(Vec<uint32_t> &operands, ref<str> name, spv::Op opcode)
      -> bool {
    uint32_t packed = 0, shift = 0;
    for (auto character : name.as_bytes()) {
      if (character == u8(0)) {
        fail(BuildErrorKind::InvalidString, opcode);
        return false;
      }
      packed |= uint32_t(character.to_primitive()) << shift;
      shift += 8;
      if (shift == 32) {
        operands.push(uint32_t(packed));
        packed = 0;
        shift = 0;
      }
    }
    operands.push(uint32_t(packed));
    return true;
  }

public:
  explicit Builder(ModuleOptions options = {}) : options_(options) {
    if ((options.version >> 16) != 1 || (options.version & 0xff0000ffu) ||
        options.version > spv::Version)
      fail(BuildErrorKind::InvalidVersion);
  }
  auto id() -> Id {
    if (error_.is_some())
      return {};
    if (next_ == 0xffffffffu) {
      fail(BuildErrorKind::IdOverflow);
      return {};
    }
    return {next_++};
  }
  void instruction(Section section, spv::Op opcode, slice<uint32_t> operands) {
    if (error_.is_some())
      return;
    if (uint32_t(section) >= uint32_t(Section::Count)) {
      fail(BuildErrorKind::InvalidSection, opcode);
      return;
    }
    const auto *info = instruction_info(opcode);
    if (!info) {
      fail(BuildErrorKind::UnknownInstruction, opcode);
      return;
    }
    if (operands.len() > usize(65534)) {
      fail(BuildErrorKind::InstructionTooLong, opcode);
      return;
    }
    for (auto position : array<unsigned, 2>{info->result, info->result_type}) {
      if (position == absent_operand)
        continue;
      if (position >= operands.len().to_primitive() ||
          operands[usize(position)] == 0 ||
          operands[usize(position)] >= next_) {
        fail(BuildErrorKind::InvalidResult, opcode);
        return;
      }
    }
    if (opcode == spv::Op::TypeInt && operands.len() == usize(3))
      (void)signed_integers_.insert(u32(operands[usize(0)]),
                                    operands[usize(2)] != 0);
    if (section == Section::Debug) {
      if (opcode == spv::Op::String || opcode == spv::Op::Source ||
          opcode == spv::Op::SourceContinued ||
          opcode == spv::Op::SourceExtension)
        section = Section::DebugSource;
      else if (opcode == spv::Op::ModuleProcessed)
        section = Section::DebugProcessed;
    }
    auto &output = sections_[usize(uint32_t(section))];
    output.push((uint32_t(operands.len().to_primitive() + 1) << 16) |
                uint32_t(opcode));
    for (auto operand : operands)
      output.push(uint32_t(operand));
  }
  template <typename... T>
  void emit(Section section, spv::Op opcode, T... operands) {
    auto encoded = words(operands...);
    instruction(section, opcode, encoded.as_slice());
  }
  auto declare(spv::Op opcode, Vec<uint32_t> operands) -> Id {
    if (error_.is_some())
      return {};
    for (const auto &existing : declarations_)
      if (existing.opcode == opcode && existing.operands == operands)
        return existing.id;
    auto allocated = id();
    auto body = insert_result(opcode, allocated, operands.as_slice());
    instruction(Section::Declarations, opcode, body.as_slice());
    if (error_.is_some())
      return {};
    declarations_.push(Declaration{opcode, rstd::move(operands), allocated});
    return allocated;
  }
  template <typename... T>
  auto result(Section section, spv::Op opcode, Id type, T... operands) -> Id {
    const auto *info = instruction_info(opcode);
    if (!info) {
      fail(BuildErrorKind::UnknownInstruction, opcode);
      return {};
    }
    if (info->result_type != 0 || info->result != 1) {
      fail(BuildErrorKind::InvalidResult, opcode);
      return {};
    }
    auto encoded = words(type, operands...);
    auto allocated = id();
    auto body = insert_result(opcode, allocated, encoded.as_slice());
    instruction(section, opcode, body.as_slice());
    return error_.is_some() ? Id{} : allocated;
  }
  auto integer(uint32_t width, bool sign = false) -> Id {
    return declare(spv::Op::TypeInt, words(width, uint32_t(sign)));
  }
  auto boolean() -> Id { return declare(spv::Op::TypeBool, {}); }
  auto pointer(Id element, spv::StorageClass storage) -> Id {
    return declare(spv::Op::TypePointer, words(storage, element));
  }
  auto constant(Id type, uint64_t bits, uint32_t width) -> Id {
    if ((width != 1 && width != 8 && width != 16 && width != 32 &&
         width != 64) ||
        (width < 64 && (bits >> width))) {
      fail(BuildErrorKind::InvalidConstant, spv::Op::Constant);
      return {};
    }
    if (width == 1)
      return declare(bits ? spv::Op::ConstantTrue : spv::Op::ConstantFalse,
                     words(type));
    const auto sign = signed_integers_.get(u32(type.value));
    auto operands = words(
        type, integer_literal_word(bits, width, sign.is_some() && **sign));
    if (width == 64)
      operands.push(uint32_t(bits >> 32));
    return declare(spv::Op::Constant, rstd::move(operands));
  }
  auto variable(Id type, spv::StorageClass storage) -> Id {
    return result(Section::Globals, spv::Op::Variable, type, storage);
  }
  void string_instruction(Section section, spv::Op opcode, Vec<uint32_t> prefix,
                          ref<str> text, slice<Id> suffix = {}) {
    if (error_.is_some() || !append_string(prefix, text, opcode))
      return;
    for (auto id : suffix)
      prefix.push(uint32_t(id.value));
    instruction(section, opcode, prefix.as_slice());
  }
  void entry_point(spv::ExecutionModel model, Id entry, ref<str> name,
                   slice<Id> interfaces = {}) {
    string_instruction(Section::EntryPoints, spv::Op::EntryPoint,
                       words(model, entry), name, interfaces);
  }
  auto finish_module() const -> Result<Module, BuildError> {
    if (error_.is_some())
      return Err(*error_);
    auto output = words(spv::MagicNumber, options_.version, options_.generator,
                        next_, 0u);
    for (const auto &section : sections_)
      for (auto value : section)
        output.push(uint32_t(value));
    auto parsed = Module::parse(rstd::move(output));
    if (parsed.is_err())
      return Err(BuildError{BuildErrorKind::InvalidModule, spv::Op::Nop,
                            parsed.unwrap_err()});
    return Ok(rstd::move(parsed).unwrap());
  }
  auto finish() const -> Result<Vec<uint8_t>, BuildError> {
    if (error_.is_some())
      return Err(*error_);
    auto output = words(spv::MagicNumber, options_.version, options_.generator,
                        next_, 0u);
    for (const auto &section : sections_)
      for (auto value : section)
        output.push(uint32_t(value));
    Vec<uint8_t> bytes;
    for (auto value : output)
      for (uint32_t shift = 0; shift < 32; shift += 8)
        bytes.push(uint8_t(value >> shift));
    return Ok(rstd::move(bytes));
  }
};
} // namespace spirvto
