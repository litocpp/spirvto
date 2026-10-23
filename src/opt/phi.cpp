module;
#include <rstd/macro.hpp>
module spirvto;
import :opt.phi;
import :opt.semantics;
import :dominance;
import rstd;

using namespace rstd::prelude;

namespace spirvto {
auto simplify_phis(Module &module) -> Result<PhiReport, Error> {
  PhiReport report;
  bool has_phi = false;
  for (const auto &instruction : module.instructions())
    has_phi |= !instruction.erased && instruction.op == spv::Op::Phi;
  if (!has_phi)
    return Ok(report);
  auto dominance = rstd_try(Dominance::build(module));
  auto edit = module.edit();
  for (auto handle : module.ordered_instructions()) {
    const auto *instruction = module.instruction(handle);
    if (instruction->op != spv::Op::Phi ||
        !dominance.reachable(instruction->block))
      continue;
    const auto incoming = rstd_try(module.phi_incoming(handle));
    Word replacement = 0;
    bool unique = true;
    for (const auto &value : incoming) {
      if (value.value == instruction->result)
        continue;
      if (replacement && replacement != value.value) {
        unique = false;
        break;
      }
      replacement = value.value;
    }
    if (!unique || !replacement ||
        !replaceable(module, *instruction, replacement))
      continue;
    const auto *definition = module.definition(replacement);
    // Mutually dependent Phis need cycle analysis before simultaneous removal.
    if (!definition || definition->op == spv::Op::Phi ||
        !dominance.available_at(module, replacement, handle))
      continue;
    auto metadata = module.result_metadata(instruction->result);
    bool available = true;
    for (const auto &use : metadata.semantic_uses) {
      if (use.instruction == handle)
        continue;
      if (!dominance.available_for_use(module, replacement, use)) {
        available = false;
        break;
      }
    }
    if (available && rstd_try(edit.replace_result(handle, replacement)))
      ++report.simplified;
  }
  if (report.simplified)
    rstd_try(edit.commit());
  return Ok(report);
}
} // namespace spirvto
