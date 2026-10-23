export module spirvto:dominance;

import rstd;
export import :module;

using namespace rstd::prelude;

export namespace spirvto {
class Dominance {
  struct Node {
    Word block = 0, function = 0, parent = 0;
    usize enter{}, exit{};
    Vec<Word> children;
  };
  const Module *module_ = nullptr;
  uint64_t revision_ = 0;
  ControlFlow cfg_;
  Vec<Node> nodes_;
  Vec<Word> roots_;
  Vec<usize> instruction_order_;
  rstd::collections::BTreeMap<u32, usize> indices_;
  auto node(Word block) const -> const Node *;

public:
  static auto build(const Module &module) -> Result<Dominance, Error>;
  auto valid_for(const Module &module) const -> bool;
  auto control_flow() const -> const ControlFlow & { return cfg_; }
  auto roots() const -> slice<Word> { return roots_.as_slice(); }
  auto children(Word block) const -> slice<Word>;
  auto reachable(Word block) const -> bool;
  auto dominates(const Module &module, Word block, Word other) const -> bool;
  auto available_at(const Module &module, Word value, usize instruction) const
      -> bool;
  auto available_for_use(const Module &module, Word value, Use use) const
      -> bool;
};
} // namespace spirvto
