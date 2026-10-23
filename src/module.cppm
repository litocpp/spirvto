export module spirvto:module;

import rstd;
export import :instructions;

using namespace rstd::prelude;

export namespace spirvto {
using Word = rstd::uint32_t;

constexpr auto integer_literal_word(uint64_t bits, Word width, bool sign)
    -> Word {
  Word value = Word(bits);
  if (sign && width > 0 && width < 32 && (value & (Word(1) << (width - 1))))
    value |= ~((Word(1) << width) - 1);
  return value;
}

enum class ErrorKind {
  InvalidHeader,
  TruncatedInstruction,
  UnknownInstruction,
  InvalidOperand,
  InvalidId,
  InvalidString,
  MissingEntryPoint,
  UnsupportedType,
  UnsupportedConstant,
  UnsupportedDecoration,
  MissingDecoration,
  RecursiveType,
  Overflow,
  InvalidRewrite,
  ReferencedId
};
struct Error {
  ErrorKind kind;
  Word word_offset;
};
struct Use {
  usize instruction;
  Word operand = 0;
  auto operator==(const Use &) const -> bool = default;
};
struct Instruction {
  Word offset = 0, count = 0, result = 0, type = 0, function = 0, block = 0;
  spv::Op op = spv::Op::Nop;
  // Words include the instruction header; operand positions index this array.
  Vec<Word> words;
  Vec<Word> id_operands;
  Vec<Word> ids;
  bool erased = false;
  auto value(Word position) const -> Word { return words[usize(position)]; }
};
class ModuleParser;
class Module {
  array<Word, 5> header_{};
  Vec<Instruction> instructions_;
  Vec<Vec<Use>> uses_;
  Vec<Vec<usize>> use_slots_;
  Vec<usize> annotation_uses_;
  Vec<usize> order_;
  Vec<usize> added_declarations_;
  rstd::collections::BTreeMap<u64, Vec<Word>> constants_;
  bool constants_indexed_ = false;
  rstd::collections::BTreeMap<u32, usize> definitions_;
  friend class ModuleParser;
  auto mutable_definition(Word id) -> Instruction *;
  void detach_use(usize handle, usize operand);

public:
  static auto parse(slice<Word> code) -> Result<Module, Error>;
  static auto parse(Vec<Word> code) -> Result<Module, Error>;
  static auto from_bytes(slice<uint8_t> code) -> Result<Module, Error>;
  auto version() const -> Word { return header_[usize(1)]; }
  auto generator() const -> Word { return header_[usize(2)]; }
  auto bound() const -> Word { return header_[usize(3)]; }
  auto instructions() const -> slice<Instruction> {
    return instructions_.as_slice();
  }
  auto instruction(usize handle) const -> const Instruction *;
  auto definition_index(Word id) const -> Option<usize>;
  auto definition(Word id) const -> const Instruction *;
  auto uses(Word id) const -> slice<Use>;
  auto has_annotations(Word id) const -> bool;
  auto replace_all_uses(Word from, Word to) -> Result<bool, Error>;
  auto erase(usize handle) -> Result<bool, Error>;
  auto constant(Word type, uint64_t bits, Word width) -> Result<Word, Error>;
  auto encode_words() const -> Vec<Word>;
  auto encode() const -> Vec<uint8_t>;
};
} // namespace spirvto
