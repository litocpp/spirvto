export module spirvto:opt.inlining;

import rstd;
export import :module;

using namespace rstd::prelude;

export namespace spirvto {
struct InlineOptions {
  Word max_callee_instructions = 256;
  Word max_growth = 4096;
  Word max_calls = 4096;
};
struct InlineReport {
  Word calls_inlined = 0;
  Word instructions_added = 0;
  Word direct_calls = 0;
  Word skipped_external = 0;
  Word skipped_recursive = 0;
  Word skipped_control_flow = 0;
  Word skipped_metadata = 0;
  Word skipped_unsupported = 0;
  Word skipped_budget = 0;
  Word skipped_dont_inline = 0;
};
auto inline_functions(Module &module, InlineOptions options = {})
    -> Result<InlineReport, Error>;
} // namespace spirvto
