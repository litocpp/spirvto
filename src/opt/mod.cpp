module;
#include <rstd/macro.hpp>
module spirvto;
import :opt;
import :opt.rewrite;
import rstd;

using namespace rstd::prelude;

namespace spirvto {
static auto instruction_count(const Module &module) -> Word {
  Word count = 0;
  for (const auto &instruction : module.instructions())
    count += !instruction.erased;
  return count;
}

auto optimize(Module &module, OptimizationOptions options)
    -> Result<OptimizationReport, Error> {
  OptimizationReport report;
  report.instructions_before = instruction_count(module);
  const auto cleanup = [&]() -> Result<bool, Error> {
    const auto rounds =
        options.max_cleanup_rounds ? options.max_cleanup_rounds : 1u;
    for (Word round = 0; round < rounds; ++round) {
      const auto revision = module.revision();
      auto rewritten = rstd_try(rewrite_simple(module));
      report.bitcasts_simplified += Word(rewritten.bitcasts);
      report.integers_rewritten += Word(rewritten.integers);
      report.composites_rewritten += Word(rewritten.composites);
      auto local = rstd_try(optimize_local(module));
      report.folded += local.folded;
      report.commoned += local.commoned;
      report.dead += local.dead;
      report.integer_folds += local.integer_folds;
      report.copies_removed += local.copies_removed;
      report.composites_simplified += local.composites_simplified;
      report.local_commoned += local.commoned;
      auto phis = rstd_try(simplify_phis(module));
      report.phis_simplified += phis.simplified;
      if (options.global_cse) {
        auto redundancy = rstd_try(eliminate_redundancy(module));
        report.commoned += redundancy.commoned;
        report.local_commoned += redundancy.local_commoned;
        report.cross_block_commoned += redundancy.cross_block_commoned;
      }
      if (options.control_flow) {
        auto cfg = rstd_try(optimize_control_flow(module));
        report.control_flow.branches += cfg.branches;
        report.control_flow.blocks += cfg.blocks;
        report.control_flow.phis += cfg.phis;
        report.control_flow.merged += cfg.merged;
        report.control_flow.functions += cfg.functions;
      }
      ++report.cleanup_rounds;
      if (module.revision() == revision)
        return Ok(false);
    }
    report.cleanup_limit_reached = true;
    return Ok(true);
  };
  rstd_try(cleanup());
  if (options.inline_functions) {
    report.inlining = rstd_try(inline_functions(module, options.inlining));
    if (report.inlining.calls_inlined)
      rstd_try(cleanup());
  }
  report.instructions_after = instruction_count(module);
  return Ok(report);
}
} // namespace spirvto
