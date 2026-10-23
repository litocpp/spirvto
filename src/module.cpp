module spirvto;
import :grammar;
import :module.cfg;
import :module.edit;
import rstd;

using namespace rstd::prelude;
using namespace spirvto;
using spv::Op;

static auto annotation_user(const Instruction &i) -> bool {
  switch (i.op) {
  case Op::Name:
  case Op::MemberName:
  case Op::Line:
  case Op::Source:
  case Op::Decorate:
  case Op::MemberDecorate:
  case Op::GroupDecorate:
  case Op::GroupMemberDecorate:
  case Op::DecorateId:
  case Op::DecorateString:
  case Op::MemberDecorateString:
  case Op::EntryPoint:
  case Op::ExecutionMode:
  case Op::ExecutionModeId:
  case Op::ExtInst:
  case Op::ExtInstWithForwardRefsKHR:
    return true;
  default:
    return false;
  }
}

namespace spirvto {
class ModuleParser {
  Module module_;
  Error error_{ErrorKind::InvalidHeader, 0};
  bool failed_ = false;
  rstd::collections::BTreeMap<u32, Word> replacements_;

  auto fail(ErrorKind kind, Word offset) -> bool {
    if (!failed_)
      error_ = {kind, offset};
    failed_ = true;
    return false;
  }
  auto schema(Op op) -> const grammar::Instruction * {
    Word low = 0;
    Word high = sizeof(grammar::instructions) / sizeof(grammar::Instruction);
    const Word count = high;
    while (low < high) {
      Word mid = low + (high - low) / 2;
      if (grammar::instructions[mid].opcode < Word(op))
        low = mid + 1;
      else
        high = mid;
    }
    return low < count && grammar::instructions[low].opcode == Word(op)
               ? &grammar::instructions[low]
               : nullptr;
  }
  auto string(Instruction &i, Word &cursor) -> bool {
    Vec<u8> bytes;
    while (cursor < i.count) {
      const Word part = i.value(cursor++);
      for (Word shift = 0; shift < 32; shift += 8) {
        const Word byte = (part >> shift) & 255;
        if (!byte) {
          if (shift < 24 && (part >> (shift + 8)))
            return fail(ErrorKind::InvalidString, i.offset + cursor - 1);
          if (String::from_utf8(rstd::move(bytes)).is_err())
            return fail(ErrorKind::InvalidString, i.offset + cursor - 1);
          return true;
        }
        bytes.push(u8(byte));
      }
    }
    return fail(ErrorKind::InvalidString, i.offset + cursor);
  }
  auto operands(Instruction &i, Word offset, Word count, Word &cursor,
                Word depth) -> bool {
    if (depth > 32)
      return fail(ErrorKind::InvalidOperand, i.offset + cursor);
    for (Word p = 0; p < count; ++p) {
      const auto operand = grammar::operands[offset + p];
      if (operand.quantifier && cursor == i.count)
        continue;
      do {
        if (!operand_value(i, operand.kind, cursor, depth + 1))
          return false;
      } while (operand.quantifier == 2 && cursor < i.count);
    }
    return true;
  }
  auto operand_value(Instruction &i, Word kind_index, Word &cursor, Word depth)
      -> bool {
    const auto kind = grammar::kinds[kind_index];
    if (kind.category == 4)
      return operands(i, kind.base, kind.bases, cursor, depth);
    if (cursor >= i.count)
      return fail(ErrorKind::TruncatedInstruction, i.offset + cursor);
    Word value = i.value(cursor);
    if (kind.special == 1)
      return string(i, cursor);
    if (kind.special == 2 ||
        (i.op == Op::Switch && kind.category == 1 && cursor >= 3)) {
      Word type = i.type;
      if (i.op == Op::Switch) {
        const auto *selector = module_.definition(i.value(1));
        if (!selector)
          return fail(ErrorKind::InvalidId, i.offset + 1);
        type = selector->type;
      }
      const auto *definition = module_.definition(type);
      if (!definition ||
          (definition->op != Op::TypeInt && definition->op != Op::TypeFloat) ||
          definition->count < 3)
        return fail(ErrorKind::InvalidOperand, i.offset + cursor);
      const Word width = definition->value(2);
      if (!width)
        return fail(ErrorKind::InvalidOperand, i.offset + cursor);
      const Word length = width / 32 + Word(width % 32 != 0);
      if (length > i.count - cursor)
        return fail(ErrorKind::InvalidOperand, i.offset + cursor);
      cursor += length;
      return true;
    }
    const Word position = cursor++;
    if (kind.category == 0) {
      if (kind.special != 3) {
        const auto replacement = replacements_.get(u32(value));
        if (replacement.is_some()) {
          value = **replacement;
          i.words[usize(position)] = value;
          const auto *info = instruction_info(i.op);
          if (info->result_type != absent_operand &&
              position == info->result_type + 1)
            i.type = value;
        }
      }
      if (!value || value >= module_.bound())
        return fail(ErrorKind::InvalidId, i.offset + position);
      if (kind.special != 3) {
        i.id_operands.push(Word(position));
        i.ids.push(Word(value));
      }
    } else if (kind.category == 2 || kind.category == 3) {
      Word remaining = value;
      bool matched = false;
      for (Word p = 0; p < kind.count; ++p) {
        const auto e = grammar::enumerants[kind.offset + p];
        const bool match =
            kind.category == 2
                ? e.value == value
                : (e.value ? (value & e.value) == e.value : value == 0);
        if (!match)
          continue;
        matched = true;
        remaining &= ~e.value;
        if (!operands(i, e.offset, e.count, cursor, depth))
          return false;
        if (kind.category == 2)
          break;
      }
      if (!matched || (kind.category == 3 && remaining))
        return fail(ErrorKind::InvalidOperand, i.offset + position);
    }
    return true;
  }
  auto index() -> bool {
    module_.definitions_ = {};
    module_.uses_ = {};
    module_.use_slots_ = {};
    module_.annotation_uses_ = {};
    module_.constants_ = {};
    module_.constants_indexed_ = false;
    for (auto &i : module_.instructions_) {
      i.id_operands = {};
      i.ids = {};
      i.result = i.type = i.function = i.block = 0;
      module_.uses_.push(Vec<Use>{});
      module_.use_slots_.push(Vec<usize>{});
      module_.annotation_uses_.push(usize(0));
    }
    Word function = 0, block = 0, offset = 5;
    for (const auto handle : module_.order_) {
      auto &i = module_.instructions_[handle];
      if (i.erased)
        continue;
      i.offset = offset;
      if (i.words.is_empty())
        return fail(ErrorKind::TruncatedInstruction, offset);
      i.count = i.words[usize(0)] >> 16;
      i.op = Op(i.words[usize(0)] & 0xffff);
      if (!i.count || usize(i.count) != i.words.len())
        return fail(ErrorKind::TruncatedInstruction, offset);
      const auto *info = instruction_info(i.op);
      if (!info || !schema(i.op))
        return fail(ErrorKind::UnknownInstruction, offset);
      if (info->result != absent_operand) {
        const Word p = info->result + 1;
        if (p >= i.count)
          return fail(ErrorKind::TruncatedInstruction, offset);
        i.result = i.value(p);
        if (!i.result || i.result >= module_.bound() ||
            module_.definitions_.get(u32(i.result)).is_some())
          return fail(ErrorKind::InvalidId, offset + p);
        (void)module_.definitions_.insert(u32(i.result), usize(handle));
      }
      if (info->result_type != absent_operand) {
        const Word p = info->result_type + 1;
        if (p >= i.count)
          return fail(ErrorKind::TruncatedInstruction, offset);
        i.type = i.value(p);
      }
      if (i.op == Op::Function) {
        if (function)
          return fail(ErrorKind::InvalidOperand, offset);
        function = i.result;
        block = 0;
      }
      if (i.op == Op::Label) {
        if (!function)
          return fail(ErrorKind::InvalidOperand, offset);
        block = i.result;
      }
      i.function = function;
      i.block = block;
      if (i.op == Op::FunctionEnd) {
        if (!function)
          return fail(ErrorKind::InvalidOperand, offset);
        function = block = 0;
      }
      if (i.count > 0xffffffffu - offset)
        return fail(ErrorKind::Overflow, offset);
      offset += i.count;
    }
    if (function)
      return fail(ErrorKind::TruncatedInstruction, 0);
    for (const auto handle : module_.order_) {
      auto &i = module_.instructions_[handle];
      if (i.erased)
        continue;
      const auto *format = schema(i.op);
      Word cursor = 1;
      if (!operands(i, format->offset, format->count, cursor, 0))
        return false;
      if (i.op == Op::SpecConstantOp && i.count >= 4) {
        const auto *operation = schema(Op(i.value(3)));
        const auto *info = instruction_info(Op(i.value(3)));
        if (!operation || !info || info->result != 1 ||
            info->result_type != 0 || operation->count < 2)
          return fail(ErrorKind::InvalidOperand, i.offset + 3);
        if (!operands(i, operation->offset + 2, operation->count - 2, cursor,
                      0))
          return false;
      }
      if (cursor != i.count)
        return fail(ErrorKind::InvalidOperand, i.offset + cursor);
      for (usize p{}; p < i.ids.len(); ++p) {
        const auto definition = module_.definition_index(i.ids[p]);
        if (definition.is_none())
          return fail(ErrorKind::InvalidId, i.offset + i.id_operands[p]);
        auto &uses = module_.uses_[*definition];
        module_.use_slots_[handle].push(uses.len());
        uses.push(Use{handle, i.id_operands[p]});
        if (annotation_user(i))
          ++module_.annotation_uses_[*definition];
      }
    }
    return true;
  }
  auto parse(slice<Word> code) -> bool {
    if (code.len() < usize(5) || code.len() > usize(0xffffffffu))
      return fail(ErrorKind::InvalidHeader, 0);
    for (usize p{}; p < usize(5); ++p)
      module_.header_[p] = code[p];
    if (code[usize(0)] != spv::MagicNumber || !module_.bound() ||
        code[usize(4)] || (module_.version() & 0xff0000ffu) ||
        module_.version() < 0x10000 || module_.version() > spv::Version)
      return fail(ErrorKind::InvalidHeader, 0);
    for (Word offset = 5; offset < code.len().to_primitive();) {
      Instruction i;
      const Word count = code[usize(offset)] >> 16;
      if (!count || count > code.len().to_primitive() - offset)
        return fail(ErrorKind::TruncatedInstruction, offset);
      for (Word p = 0; p < count; ++p)
        i.words.push(Word(code[usize(offset + p)]));
      module_.order_.push(module_.instructions_.len());
      module_.instructions_.push(rstd::move(i));
      offset += count;
    }
    return index();
  }

public:
  auto run(slice<Word> code) -> Result<Module, Error> {
    if (!parse(code))
      return Err(error_);
    return Ok(rstd::move(module_));
  }
  auto rebuild(Module module, slice<IdReplacement> replacements)
      -> Result<Module, Error> {
    module_ = rstd::move(module);
    for (const auto &replacement : replacements)
      (void)replacements_.insert(u32(replacement.from), Word(replacement.to));
    if (!index())
      return Err(error_);
    return Ok(rstd::move(module_));
  }
};
} // namespace spirvto

auto Module::rebuild(Module module, slice<IdReplacement> replacements)
    -> Result<Module, Error> {
  return ModuleParser().rebuild(rstd::move(module), replacements);
}
auto Module::parse(slice<Word> code) -> Result<Module, Error> {
  return ModuleParser().run(code);
}
auto Module::parse(Vec<Word> code) -> Result<Module, Error> {
  return parse(code.as_slice());
}
auto Module::from_bytes(slice<uint8_t> code) -> Result<Module, Error> {
  if (code.len() % usize(4) != usize(0))
    return Err(Error{ErrorKind::InvalidHeader, 0});
  Vec<Word> words;
  for (usize p{}; p < code.len(); p += usize(4)) {
    Word word = 0;
    for (Word byte = 0; byte < 4; ++byte)
      word |= Word(code[p + usize(byte)]) << (byte * 8);
    words.push(Word(word));
  }
  return parse(rstd::move(words));
}
auto Module::instruction(usize handle) const -> const Instruction * {
  if (handle >= instructions_.len() || instructions_[handle].erased)
    return nullptr;
  return &instructions_[handle];
}
auto Module::definition_index(Word id) const -> Option<usize> {
  const auto index = definitions_.get(u32(id));
  if (index.is_none() || instructions_[**index].erased)
    return None<usize>();
  return Some(usize(**index));
}
auto Module::definition(Word id) const -> const Instruction * {
  const auto index = definition_index(id);
  return index.is_some() ? &instructions_[*index] : nullptr;
}
auto Module::mutable_definition(Word id) -> Instruction * {
  const auto index = definition_index(id);
  return index.is_some() ? &instructions_[*index] : nullptr;
}
auto Module::uses(Word id) const -> slice<Use> {
  const auto index = definition_index(id);
  return index.is_some() ? uses_[*index].as_slice() : slice<Use>{};
}
auto Module::has_annotations(Word id) const -> bool {
  const auto index = definition_index(id);
  return index.is_some() && annotation_uses_[*index] != usize(0);
}
auto Module::is_annotation(usize handle) const -> bool {
  const auto *i = instruction(handle);
  return i && annotation_user(*i);
}
void Module::detach_use(usize handle, usize operand) {
  auto &i = instructions_[handle];
  const auto definition = definition_index(i.ids[operand]);
  auto &uses = uses_[*definition];
  const usize slot = use_slots_[handle][operand];
  if (annotation_user(i))
    --annotation_uses_[*definition];
  auto last = uses.pop().unwrap();
  if (slot < uses.len()) {
    uses[slot] = last;
    const auto &moved = instructions_[last.instruction];
    for (usize p{}; p < moved.id_operands.len(); ++p)
      if (moved.id_operands[p] == last.operand) {
        use_slots_[last.instruction][p] = slot;
        break;
      }
  }
}
auto Module::replace_all_uses(Word from, Word to) -> Result<bool, Error> {
  const auto from_index = definition_index(from);
  const auto to_index = definition_index(to);
  if (from_index.is_none() || to_index.is_none())
    return Err(Error{ErrorKind::InvalidId, 0});
  const auto &source = instructions_[*from_index];
  const auto &target = instructions_[*to_index];
  if (!source.type || source.type != target.type)
    return Err(Error{ErrorKind::InvalidRewrite, source.offset});
  if (from == to || uses_[*from_index].is_empty())
    return Ok(false);
  auto pending = rstd::move(uses_[*from_index]);
  uses_[*from_index] = Vec<Use>{};
  auto &target_uses = uses_[*to_index];
  annotation_uses_[*to_index] += annotation_uses_[*from_index];
  annotation_uses_[*from_index] = usize(0);
  for (const auto &use : pending) {
    auto &user = instructions_[use.instruction];
    user.words[usize(use.operand)] = to;
    for (usize p{}; p < user.id_operands.len(); ++p)
      if (user.id_operands[p] == use.operand) {
        user.ids[p] = to;
        use_slots_[use.instruction][p] = target_uses.len();
        break;
      }
    target_uses.push(Use(use));
  }
  ++revision_;
  return Ok(true);
}
auto Module::erase(usize handle) -> Result<bool, Error> {
  if (handle >= instructions_.len())
    return Err(Error{ErrorKind::InvalidId, 0});
  auto &i = instructions_[handle];
  if (i.erased)
    return Ok(false);
  if (!uses_[handle].is_empty())
    return Err(Error{ErrorKind::ReferencedId, i.offset});
  for (usize p{}; p < i.id_operands.len(); ++p)
    detach_use(handle, p);
  i.erased = true;
  ++revision_;
  return Ok(true);
}
auto Module::constant(Word type, uint64_t bits, Word width)
    -> Result<Word, Error> {
  const auto *definition = this->definition(type);
  if (!definition ||
      (definition->op != Op::TypeBool && definition->op != Op::TypeInt) ||
      (width != 1 && width != 8 && width != 16 && width != 32 && width != 64) ||
      (width < 64 && (bits >> width)) ||
      (definition->op == Op::TypeBool
           ? width != 1
           : (width == 1 || definition->value(2) != width)))
    return Err(Error{ErrorKind::UnsupportedConstant, 0});
  const Op op =
      width == 1 ? (bits ? Op::ConstantTrue : Op::ConstantFalse) : Op::Constant;
  const bool sign = definition->op == Op::TypeInt && definition->value(3) != 0;
  const Word low_word = integer_literal_word(bits, width, sign);
  const uint64_t literal =
      uint64_t(low_word) | (width == 64 ? bits & 0xffffffff00000000ull : 0);

  const auto key = [](Word type, uint64_t value) -> u64 {
    uint64_t hash =
        (uint64_t(type) ^ 14695981039346656037ull) * 1099511628211ull;
    hash = (hash ^ Word(value)) * 1099511628211ull;
    return u64((hash ^ Word(value >> 32)) * 1099511628211ull);
  };
  const auto remember = [&](Word id, Word type, uint64_t value) {
    const auto hash = key(type, value);
    auto bucket = constants_.get_mut(hash);
    if (bucket.is_some())
      (**bucket).push(Word(id));
    else {
      Vec<Word> ids;
      ids.push(Word(id));
      (void)constants_.insert(hash, rstd::move(ids));
    }
  };
  if (!constants_indexed_) {
    for (const auto &i : instructions_) {
      if (i.erased)
        continue;
      if (i.op == Op::ConstantTrue || i.op == Op::ConstantFalse)
        remember(i.result, i.type, i.op == Op::ConstantTrue ? 1 : 0);
      else if (i.op == Op::Constant && i.count >= 4 && i.count <= 5) {
        const uint64_t value = uint64_t(i.value(3)) |
                               (i.count == 5 ? uint64_t(i.value(4)) << 32 : 0);
        remember(i.result, i.type, value);
      }
    }
    constants_indexed_ = true;
  }
  const auto bucket = constants_.get(key(type, literal));
  if (bucket.is_some())
    for (const auto id : **bucket) {
      const auto *i = this->definition(id);
      if (!i || i->type != type || i->op != op || has_annotations(id))
        continue;
      if (width == 1 || (i->value(3) == low_word &&
                         (width <= 32 || i->value(4) == Word(bits >> 32))))
        return Ok(Word(i->result));
    }
  if (bound() == 0xffffffffu)
    return Err(Error{ErrorKind::Overflow, 0});
  Instruction i;
  i.op = op;
  i.type = type;
  i.result = header_[usize(3)]++;
  i.count = width == 1 ? 3 : (width == 64 ? 5 : 4);
  i.words.push((i.count << 16) | Word(op));
  i.words.push(Word(type));
  i.words.push(Word(i.result));
  if (width != 1)
    i.words.push(Word(low_word));
  if (width == 64)
    i.words.push(Word(bits >> 32));
  i.id_operands.push(Word(1));
  i.ids.push(Word(type));
  const Word result = i.result;
  const usize handle = instructions_.len();
  (void)definitions_.insert(u32(result), handle);
  instructions_.push(rstd::move(i));
  uses_.push(Vec<Use>{});
  use_slots_.push(Vec<usize>{});
  annotation_uses_.push(usize(0));
  const auto type_index = definition_index(type);
  use_slots_[handle].push(uses_[*type_index].len());
  uses_[*type_index].push(Use{handle, 1});
  added_declarations_.push(usize(handle));
  remember(result, type, literal);
  ++revision_;
  return Ok(result);
}
auto Module::ordered_instructions() const -> Vec<usize> {
  Vec<usize> output;
  const auto append = [&](usize handle) {
    if (!instructions_[handle].erased)
      output.push(usize(handle));
  };
  bool declarations_added = false;
  for (const auto handle : order_) {
    if (!declarations_added && instructions_[handle].op == Op::Function) {
      for (const auto declaration : added_declarations_)
        append(declaration);
      declarations_added = true;
    }
    append(handle);
  }
  if (!declarations_added)
    for (const auto declaration : added_declarations_)
      append(declaration);
  return output;
}
auto Module::encode_words() const -> Vec<Word> {
  Vec<Word> output;
  for (const auto word : header_)
    output.push(Word(word));
  for (const auto handle : ordered_instructions())
    for (const auto word : instructions_[handle].words)
      output.push(Word(word));
  return output;
}

auto Module::encode() const -> Vec<uint8_t> {
  Vec<uint8_t> bytes;
  for (const auto word : encode_words())
    for (Word shift = 0; shift < 32; shift += 8)
      bytes.push(uint8_t(word >> shift));
  return bytes;
}

auto Module::has_extension(ref<str> name) const -> bool {
  const auto bytes = name.as_bytes();
  for (const auto handle : ordered_instructions()) {
    const auto &i = instructions_[handle];
    if (i.op != Op::Extension)
      continue;
    usize cursor{};
    bool equal = true;
    for (Word p = 1; p < i.count && equal; ++p)
      for (Word shift = 0; shift < 32; shift += 8) {
        const auto byte = u8((i.value(p) >> shift) & 255);
        if (byte == u8(0)) {
          if (cursor == bytes.len())
            return true;
          equal = false;
          break;
        }
        if (cursor >= bytes.len() || byte != bytes[cursor++]) {
          equal = false;
          break;
        }
      }
  }
  return false;
}
