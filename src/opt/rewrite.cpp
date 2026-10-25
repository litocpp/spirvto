module;
#include <rstd/macro.hpp>
module spirvto;
import :opt.rewrite;
import :opt.semantics;
import :opt.simplify;
import rstd;

using namespace rstd::prelude;

namespace spirvto {
auto rewrite_simple(Module &module) -> Result<RewriteReport, Error> {
  struct Rewrite {
    usize handle;
    InstructionData data;
  };
  RewriteReport report;
  Vec<Rewrite> rewrites;
  for (auto handle : module.ordered_instructions()) {
    auto *instruction = module.instruction(handle);
    if (!instruction || instruction->erased || !instruction->result ||
        !instruction->function || !instruction->block ||
        !can_rewrite_result(module, instruction->result))
      continue;
    auto rewritten = rewrite_bitcast(module, *instruction);
    if (rewritten.is_some())
      ++report.bitcasts;
    else {
      rewritten = rewrite_composite(module, *instruction);
      if (rewritten.is_some())
        ++report.composites;
      else {
        rewritten = rstd_try(rewrite_integer(module, *instruction));
        if (rewritten.is_some())
          ++report.integers;
      }
    }
    if (rewritten.is_some())
      rewrites.push(Rewrite{handle, rstd::move(*rewritten)});
  }
  if (!rewrites.is_empty()) {
    auto edit = module.edit();
    for (auto &rewrite : rewrites)
      rstd_try(edit.replace(rewrite.handle, rstd::move(rewrite.data)));
    rstd_try(edit.commit());
  }
  report.integers += rstd_try(rewrite_integer_offsets(module));
  return Ok(report);
}
} // namespace spirvto
