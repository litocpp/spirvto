module spirvto;
import :module.edit;
import rstd;

using namespace rstd::prelude;
using namespace spirvto;
using spv::Op;

auto InstructionData::branch(Word target) -> InstructionData {
  InstructionData data;
  data.op = Op::Branch;
  data.operands.push(Word(target));
  return data;
}
auto InstructionData::phi(Word type, Word result, slice<PhiIncoming> incoming)
    -> InstructionData {
  InstructionData data;
  data.op = Op::Phi;
  data.operands.push(Word(type));
  data.operands.push(Word(result));
  for (const auto &pair : incoming) {
    data.operands.push(Word(pair.value));
    data.operands.push(Word(pair.parent));
  }
  return data;
}
auto Module::clone_instruction(usize handle,
                               slice<IdReplacement> replacements) const
    -> Result<InstructionData, Error> {
  return clone_instruction(handle, InstructionRemap(replacements));
}
InstructionRemap::InstructionRemap(slice<IdReplacement> replacements) {
  for (const auto &replacement : replacements)
    (void)ids_.insert(u32(replacement.from), Word(replacement.to));
}
auto Module::clone_instruction(usize handle,
                               const InstructionRemap &replacements) const
    -> Result<InstructionData, Error> {
  const auto *i = instruction(handle);
  if (!i)
    return Err(Error{ErrorKind::InvalidId, 0});
  InstructionData data;
  data.op = i->op;
  for (Word p = 1; p < i->count; ++p)
    data.operands.push(Word(i->value(p)));
  const auto remap = [&](Word position) {
    auto &value = data.operands[usize(position - 1)];
    const auto found = replacements.ids_.get(u32(value));
    if (found.is_some())
      value = **found;
  };
  for (const auto position : i->id_operands)
    remap(position);
  const auto *info = instruction_info(i->op);
  if (info->result != absent_operand)
    remap(info->result + 1);
  return Ok(rstd::move(data));
}
ModuleEdit::ModuleEdit(Module &module)
    : module_(&module), revision_(module.revision_), bound_(module.bound()),
      next_handle_(module.instructions_.len()) {}
auto Module::edit() -> ModuleEdit { return ModuleEdit(*this); }
auto ModuleEdit::valid_handle(usize handle) const -> bool {
  return !finished_ && module_->revision_ == revision_ &&
         (module_->instruction(handle) ||
          (handle >= module_->instructions_.len() && handle < next_handle_));
}
auto ModuleEdit::next_id() -> Result<Word, Error> {
  if (finished_ || module_->revision_ != revision_)
    return Err(Error{ErrorKind::InvalidRewrite, 0});
  if (bound_ == 0xffffffffu)
    return Err(Error{ErrorKind::Overflow, 0});
  return Ok(Word(bound_++));
}
auto ModuleEdit::replace(usize handle, InstructionData data)
    -> Result<bool, Error> {
  if (!valid_handle(handle))
    return Err(Error{ErrorKind::InvalidRewrite, 0});
  if (data.operands.len() >= usize(65535))
    return Err(Error{ErrorKind::Overflow, 0});
  edits_.push(Edit{Kind::Replace, handle, {}, rstd::move(data)});
  return Ok(true);
}
auto ModuleEdit::erase(usize handle) -> Result<bool, Error> {
  if (!valid_handle(handle))
    return Err(Error{ErrorKind::InvalidRewrite, 0});
  edits_.push(Edit{Kind::Erase, handle, {}, {}});
  return Ok(true);
}
auto ModuleEdit::erase_result(usize handle) -> Result<bool, Error> {
  if (!valid_handle(handle))
    return Err(Error{ErrorKind::InvalidRewrite, 0});
  const auto *i = module_->instruction(handle);
  if (!i || !i->result || !i->type)
    return Err(Error{ErrorKind::InvalidRewrite, i ? i->offset : 0});
  auto metadata = module_->result_metadata(i->result);
  if (!metadata.semantic_uses.is_empty() || !metadata.pinned_uses.is_empty())
    return Err(Error{ErrorKind::ReferencedId, i->offset});
  for (const auto name : metadata.names)
    edits_.push(Edit{Kind::Erase, name, {}, {}});
  for (const auto &decoration : metadata.decorations)
    edits_.push(Edit{Kind::Erase, decoration.instruction, {}, {}});
  edits_.push(Edit{Kind::Erase, handle, {}, {}});
  return Ok(true);
}
auto ModuleEdit::replace_result(usize handle, Word replacement)
    -> Result<bool, Error> {
  if (!valid_handle(handle))
    return Err(Error{ErrorKind::InvalidRewrite, 0});
  const auto *i = module_->instruction(handle);
  const auto *target = module_->definition(replacement);
  if (!i || !i->result || !i->type || !target || i->type != target->type ||
      !module_->same_result_metadata(i->result, replacement))
    return Err(Error{ErrorKind::InvalidRewrite, i ? i->offset : 0});
  if (i->result == replacement)
    return Ok(false);
  for (const auto operand : target->ids)
    if (operand == i->result)
      return Err(Error{ErrorKind::InvalidRewrite, i->offset});
  auto metadata = module_->result_metadata(i->result);
  for (const auto name : metadata.names)
    edits_.push(Edit{Kind::Erase, name, {}, {}});
  for (const auto &decoration : metadata.decorations)
    edits_.push(Edit{Kind::Erase, decoration.instruction, {}, {}});
  edits_.push(Edit{Kind::Erase, handle, {}, {}});
  replacements_.push(IdReplacement{i->result, replacement});
  return Ok(true);
}
auto ModuleEdit::insert_before(usize anchor, InstructionData data)
    -> Result<usize, Error> {
  if (!valid_handle(anchor))
    return Err(Error{ErrorKind::InvalidRewrite, 0});
  if (data.operands.len() >= usize(65535))
    return Err(Error{ErrorKind::Overflow, 0});
  const usize handle = next_handle_++;
  edits_.push(Edit{Kind::Insert, handle, anchor, rstd::move(data)});
  return Ok(usize(handle));
}
auto ModuleEdit::move_before(usize handle, usize anchor)
    -> Result<bool, Error> {
  if (!valid_handle(handle) || !valid_handle(anchor) || handle == anchor)
    return Err(Error{ErrorKind::InvalidRewrite, 0});
  edits_.push(Edit{Kind::Move, handle, anchor, {}});
  return Ok(true);
}
auto ModuleEdit::replace_all_uses(Word from, Word to) -> Result<bool, Error> {
  if (finished_ || module_->revision_ != revision_ || !from || !to ||
      from >= bound_ || to >= bound_)
    return Err(Error{ErrorKind::InvalidRewrite, 0});
  if (from == to)
    return Ok(false);
  replacements_.push(IdReplacement{from, to});
  return Ok(true);
}
auto ModuleEdit::commit() -> Result<bool, Error> {
  if (finished_ || module_->revision_ != revision_)
    return Err(Error{ErrorKind::InvalidRewrite, 0});
  finished_ = true;
  if (edits_.is_empty() && replacements_.is_empty() &&
      bound_ == module_->bound())
    return Ok(false);
  Module candidate;
  candidate.header_ = module_->header_;
  candidate.header_[usize(3)] = bound_;
  candidate.revision_ = revision_ + 1;
  Vec<Vec<usize>> before;
  Vec<Word> relocated, state;
  for (usize handle{}; handle < next_handle_; ++handle) {
    Instruction i;
    const auto *source = module_->instruction(handle);
    if (source)
      for (const auto word : source->words)
        i.words.push(Word(word));
    else
      i.erased = true;
    candidate.instructions_.push(rstd::move(i));
    before.push(Vec<usize>{});
    relocated.push(Word(0));
    state.push(Word(0));
  }
  for (auto &edit : edits_) {
    auto &i = candidate.instructions_[edit.handle];
    if (edit.kind == Kind::Erase) {
      i.erased = true;
      continue;
    }
    if (edit.kind == Kind::Insert || edit.kind == Kind::Move) {
      if (relocated[edit.handle])
        return Err(Error{ErrorKind::InvalidRewrite, 0});
      relocated[edit.handle] = 1;
      before[edit.anchor].push(usize(edit.handle));
    }
    if (edit.kind == Kind::Move)
      continue;
    i.erased = false;
    i.words = {};
    i.words.push((Word(edit.data.operands.len().to_primitive() + 1) << 16) |
                 Word(edit.data.op));
    for (const auto word : edit.data.operands)
      i.words.push(Word(word));
  }
  struct Pending {
    usize handle, child;
  };
  Vec<Pending> pending;
  for (const auto root : module_->ordered_instructions()) {
    if (relocated[root])
      continue;
    state[root] = 1;
    pending.push(Pending{root, usize(0)});
    while (!pending.is_empty()) {
      auto &current = pending[pending.len() - usize(1)];
      const auto handle = current.handle;
      if (current.child < before[handle].len()) {
        const auto child = before[handle][current.child++];
        if (state[child] == 1)
          return Err(Error{ErrorKind::InvalidRewrite, 0});
        if (state[child] == 0) {
          state[child] = 1;
          pending.push(Pending{child, usize(0)});
        }
      } else {
        state[handle] = 2;
        if (!candidate.instructions_[handle].erased)
          candidate.order_.push(usize(handle));
        (void)pending.pop();
      }
    }
  }
  for (usize handle{}; handle < next_handle_; ++handle)
    if (relocated[handle] && state[handle] != 2)
      return Err(Error{ErrorKind::InvalidRewrite, 0});
  auto rebuilt =
      Module::rebuild(rstd::move(candidate), replacements_.as_slice());
  if (rebuilt.is_err())
    return Err(rebuilt.unwrap_err());
  *module_ = rebuilt.unwrap();
  return Ok(true);
}
