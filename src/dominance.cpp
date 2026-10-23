module;
#include <rstd/macro.hpp>
module spirvto;
import :dominance;
import rstd;

using namespace rstd::prelude;
using rstd::collections::BTreeMap;

namespace spirvto {
auto Dominance::node(Word block) const -> const Node * {
  const auto index = indices_.get(u32(block));
  return index.is_some() ? &nodes_[**index] : nullptr;
}

auto Dominance::build(const Module &module) -> Result<Dominance, Error> {
  Dominance result;
  result.module_ = &module;
  result.revision_ = module.revision();
  result.cfg_ = rstd_try(module.control_flow());
  result.instruction_order_.resize(module.instructions().len(), usize(0));
  usize order{};
  for (auto handle : module.ordered_instructions())
    result.instruction_order_[handle] = order++;

  struct Visit {
    Word block;
    usize next{};
  };
  for (const auto &function : result.cfg_.functions()) {
    if (function.blocks.is_empty())
      continue;
    const auto root = function.blocks[usize(0)];
    result.roots_.push(Word(root));
    BTreeMap<u32, bool> seen;
    Vec<Visit> pending;
    Vec<Word> postorder;
    (void)seen.insert(u32(root), true);
    pending.push(Visit{root});
    while (!pending.is_empty()) {
      auto &visit = pending[pending.len() - usize(1)];
      const auto &successors = result.cfg_.block(visit.block)->successors;
      if (visit.next == successors.len()) {
        postorder.push(Word(visit.block));
        (void)pending.pop();
        continue;
      }
      const auto successor = successors[visit.next++];
      if (seen.insert(u32(successor), true).is_none())
        pending.push(Visit{successor});
    }

    const auto first = result.nodes_.len();
    while (!postorder.is_empty()) {
      const auto block = postorder.pop().unwrap();
      (void)result.indices_.insert(u32(block), result.nodes_.len());
      result.nodes_.push(Node{block, function.id, block == root ? root : 0});
    }
    auto index = [&](Word block) { return **result.indices_.get(u32(block)); };
    auto intersect = [&](Word left, Word right) {
      auto a = index(left), b = index(right);
      while (a != b) {
        while (a > b)
          a = index(result.nodes_[a].parent);
        while (b > a)
          b = index(result.nodes_[b].parent);
      }
      return result.nodes_[a].block;
    };
    bool changed = true;
    while (changed) {
      changed = false;
      for (usize n = first + usize(1); n < result.nodes_.len(); ++n) {
        auto &node = result.nodes_[n];
        Word parent = 0;
        for (auto predecessor : result.cfg_.block(node.block)->predecessors) {
          const auto *previous = result.node(predecessor);
          if (!previous || !previous->parent)
            continue;
          parent = parent ? intersect(parent, predecessor) : predecessor;
        }
        if (node.parent != parent) {
          node.parent = parent;
          changed = true;
        }
      }
    }
    for (usize n = first + usize(1); n < result.nodes_.len(); ++n) {
      const auto block = result.nodes_[n].block;
      result.nodes_[index(result.nodes_[n].parent)].children.push(Word(block));
    }
    usize tick{};
    pending.push(Visit{root});
    result.nodes_[index(root)].enter = tick++;
    while (!pending.is_empty()) {
      auto &visit = pending[pending.len() - usize(1)];
      auto &node = result.nodes_[index(visit.block)];
      if (visit.next == node.children.len()) {
        node.exit = tick++;
        (void)pending.pop();
        continue;
      }
      const auto child = node.children[visit.next++];
      result.nodes_[index(child)].enter = tick++;
      pending.push(Visit{child});
    }
  }
  return Ok(rstd::move(result));
}

auto Dominance::valid_for(const Module &module) const -> bool {
  return module_ == &module && revision_ == module.revision();
}

auto Dominance::children(Word block) const -> slice<Word> {
  const auto *found = node(block);
  return found ? found->children.as_slice() : slice<Word>{};
}

auto Dominance::reachable(Word block) const -> bool {
  return node(block) != nullptr;
}

auto Dominance::dominates(const Module &module, Word block, Word other) const
    -> bool {
  if (!valid_for(module))
    return false;
  const auto *a = node(block), *b = node(other);
  return a && b && a->function == b->function && a->enter <= b->enter &&
         b->exit <= a->exit;
}

auto Dominance::available_at(const Module &module, Word value,
                             usize instruction) const -> bool {
  if (!valid_for(module))
    return false;
  const auto *use = module.instruction(instruction);
  const auto *definition = module.definition(value);
  if (!use || use->erased || !definition || !definition->type || !use->block ||
      !reachable(use->block))
    return false;
  if (!definition->function)
    return true;
  if (definition->function != use->function)
    return false;
  if (definition->op == spv::Op::FunctionParameter)
    return true;
  if (definition->block != use->block)
    return dominates(module, definition->block, use->block);
  const auto handle = module.definition_index(value);
  return handle.is_some() &&
         instruction_order_[*handle] < instruction_order_[instruction];
}

auto Dominance::available_for_use(const Module &module, Word value,
                                  Use use) const -> bool {
  if (!valid_for(module))
    return false;
  const auto *instruction = module.instruction(use.instruction);
  if (!instruction || instruction->erased)
    return false;
  if (instruction->op != spv::Op::Phi)
    return available_at(module, value, use.instruction);
  if (use.operand < 3 || !(use.operand & 1) ||
      use.operand + 1 >= instruction->count || !reachable(instruction->block))
    return false;
  const auto predecessor = instruction->value(use.operand + 1);
  const auto *block = cfg_.block(predecessor);
  if (!block || block->terminator.is_none())
    return false;
  bool edge = false;
  for (auto successor : block->successors)
    edge |= successor == instruction->block;
  return edge && available_at(module, value, *block->terminator);
}
} // namespace spirvto
