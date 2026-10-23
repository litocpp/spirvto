module;
#include <rstd/macro.hpp>
module spirvto;
import :opt.redundancy;
import :opt.cse;
import :dominance;
import :opt.semantics;
import rstd;

using namespace rstd::prelude;
using rstd::collections::BTreeMap;

namespace spirvto {
class RedundancyElimination {
  Module &module_;
  const Dominance &dominance_;
  ModuleEdit edit_;
  RedundancyReport report_;
  BTreeMap<u32, Word> replacements_;
  BTreeMap<u64, Vec<usize>> expressions_;
  Vec<u64> undo_;

  auto canonical(Word value) const -> Word {
    const auto replacement = replacements_.get(u32(value));
    return replacement.is_some() ? **replacement : value;
  }

  auto expression_words(const Instruction &instruction) const -> Vec<Word> {
    return canonical_expression_words(
        instruction, [&](Word value) { return canonical(value); });
  }

  auto process(usize handle) -> Result<bool, Error> {
    const auto &instruction = *module_.instruction(handle);
    if (!can_common(module_, instruction))
      return Ok(false);
    const auto words = expression_words(instruction);
    const ExpressionKey key{instruction.result, words.as_slice()};
    const auto hash = key.hash();
    const auto candidates = expressions_.get(u64(hash));
    if (candidates.is_some()) {
      for (auto candidate : **candidates) {
        const auto &earlier = *module_.instruction(candidate);
        const auto earlier_words = expression_words(earlier);
        if (!key.equivalent(module_, ExpressionKey{earlier.result,
                                                   earlier_words.as_slice()}) ||
            !dominance_.available_at(module_, earlier.result, handle))
          continue;
        bool available = true;
        for (const auto &use :
             module_.result_metadata(instruction.result).semantic_uses)
          available &=
              dominance_.available_for_use(module_, earlier.result, use);
        if (!available)
          continue;
        rstd_try(edit_.replace_result(handle, earlier.result));
        (void)replacements_.insert(u32(instruction.result),
                                   Word(earlier.result));
        ++report_.commoned;
        if (earlier.block == instruction.block)
          ++report_.local_commoned;
        else
          ++report_.cross_block_commoned;
        return Ok(true);
      }
    }
    auto bucket = expressions_.get_mut(u64(hash));
    if (bucket.is_some())
      (**bucket).push(usize(handle));
    else {
      Vec<usize> entries;
      entries.push(usize(handle));
      (void)expressions_.insert(u64(hash), rstd::move(entries));
    }
    undo_.push(u64(hash));
    return Ok(false);
  }

public:
  RedundancyElimination(Module &module, const Dominance &dominance)
      : module_(module), dominance_(dominance), edit_(module.edit()) {}

  auto run() -> Result<RedundancyReport, Error> {
    struct Visit {
      Word block;
      usize child{}, undo{};
      bool entered = false;
    };
    Vec<Visit> pending;
    for (auto root : dominance_.roots()) {
      pending.push(Visit{root});
      while (!pending.is_empty()) {
        auto &visit = pending[pending.len() - usize(1)];
        if (!visit.entered) {
          visit.entered = true;
          visit.undo = undo_.len();
          for (auto handle :
               dominance_.control_flow().block(visit.block)->instructions)
            rstd_try(process(handle));
        }
        const auto children = dominance_.children(visit.block);
        if (visit.child < children.len()) {
          const auto child = children[visit.child++];
          pending.push(Visit{child});
          continue;
        }
        while (undo_.len() > visit.undo) {
          const auto hash = undo_.pop().unwrap();
          auto bucket = expressions_.get_mut(hash);
          (void)(**bucket).pop();
          if ((**bucket).is_empty())
            (void)expressions_.remove(hash);
        }
        (void)pending.pop();
      }
    }
    if (report_.commoned)
      rstd_try(edit_.commit());
    return Ok(report_);
  }
};

auto eliminate_redundancy(Module &module) -> Result<RedundancyReport, Error> {
  const auto dominance = rstd_try(Dominance::build(module));
  return RedundancyElimination(module, dominance).run();
}
} // namespace spirvto
