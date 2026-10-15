#!/usr/bin/env python3
"""Generate SPIR-V declarations and operand schemas from the pinned Khronos grammar."""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
PIN = json.loads(Path(__file__).with_name('registry.json').read_text())
NOTICE = '// Generated from Khronos SPIR-V JSON grammar; do not edit.\n// clang-format off\n'


def generate(upstream):
    source = upstream / PIN['grammar']
    if hashlib.sha256(source.read_bytes()).hexdigest() != PIN['sha256']:
        raise ValueError('upstream grammar checksum mismatch')
    grammar = json.loads(source.read_text())
    extensions = []
    for extension in PIN.get('extensions', []):
        raw = (upstream / extension['grammar']).read_bytes()
        if hashlib.sha256(raw).hexdigest() != extension['sha256']:
            raise ValueError('extension grammar checksum mismatch')
        extensions.append((extension['name'], json.loads(raw)))
    kinds = grammar['operand_kinds']
    indices = {kind['kind']: index for index, kind in enumerate(kinds)}
    module = [NOTICE, '// Copyright 2014-2024 The Khronos Group Inc. SPDX-License-Identifier: MIT\n',
              'export module spirvto:spirv;\n\nexport namespace spirvto::spv {\n',
              f'inline constexpr unsigned MagicNumber = {grammar["magic_number"]}u;\n',
              f'inline constexpr unsigned Version = {(grammar["major_version"] << 16) | (grammar["minor_version"] << 8)}u;\n']
    def enum(name, entries):
        module.append(f'enum class {name} : unsigned {{\n')
        used = set()
        for label, value, aliases in entries:
            for alias in [label, *aliases]:
                if alias[0].isdigit():
                    alias = '_' + alias
                if alias in used:
                    continue
                used.add(alias)
                module.append(f'    {alias} = {value},\n')
        module.append('};\n')
    enum('Op', [(i['opname'][2:], i['opcode'], [a[2:] for a in i.get('aliases', [])])
                for i in grammar['instructions']])
    for kind in kinds:
        if kind['category'] in ('ValueEnum', 'BitEnum'):
            enum(kind['kind'], [(e['enumerant'], e['value'], e.get('aliases', []))
                                for e in kind['enumerants']])
    module.append('}\n')
    (ROOT / 'src/spirv.cppm').write_text(''.join(module))
    for name, extension in extensions:
        generated = [NOTICE,
            '// Copyright 2014-2024 The Khronos Group Inc. SPDX-License-Identifier: MIT\n',
            f'export module spirvto:{name};\n',
            f'export namespace spirvto::{name} {{\n',
            f'inline constexpr unsigned Version = {extension["version"]}u;\n',
            'enum class Op : unsigned {\n']
        generated.extend(f'    {item["opname"]} = {item["opcode"]}u,\n'
                         for item in extension['instructions'])
        generated.append('};\n}\n')
        (ROOT / f'src/{name}.cppm').write_text(''.join(generated))


    # Id positions count encoded operand words, excluding the instruction header.
    result_rows = []
    seen_results = set()
    for inst in sorted(grammar['instructions'], key=lambda item: item['opcode']):
        if inst['opcode'] in seen_results:
            continue
        seen_results.add(inst['opcode'])
        positions = {'IdResult': 0xffffffff, 'IdResultType': 0xffffffff}
        fixed_prefix = True
        for index, operand in enumerate(inst.get('operands', [])):
            kind = operand['kind']
            if kind in positions:
                if not fixed_prefix or operand.get('quantifier'):
                    raise ValueError(f"non-fixed result position in {inst['opname']}")
                positions[kind] = index
            fixed_prefix &= (kind.startswith('Id') and not operand.get('quantifier'))
        result_rows.append((inst['opcode'], positions['IdResult'], positions['IdResultType']))
    info = [NOTICE,
            '// Copyright 2014-2024 The Khronos Group Inc. SPDX-License-Identifier: MIT\n',
            'export module spirvto:instructions;\nexport import :spirv;\n',
            'export namespace spirvto {\n',
            'inline constexpr unsigned absent_operand = 0xffffffffu;\n',
            'struct InstructionInfo { spv::Op opcode; unsigned result, result_type; };\n',
            'inline constexpr InstructionInfo instruction_infos[] = {\n']
    info.extend(f'    {{static_cast<spv::Op>({op}u), {result}u, {type_}u}},\n'
                for op, result, type_ in result_rows)
    info.extend(['};\n',
        'constexpr auto instruction_info(spv::Op opcode) -> const InstructionInfo* {\n',
        '    unsigned low = 0, high = sizeof(instruction_infos) / sizeof(InstructionInfo);\n',
        '    const auto count = high;\n',
        '    while (low < high) {\n',
        '        auto middle = low + (high - low) / 2;\n',
        '        if (unsigned(instruction_infos[middle].opcode) < unsigned(opcode)) low = middle + 1;\n',
        '        else high = middle;\n',
        '    }\n',
        '    return low < count && instruction_infos[low].opcode == opcode ? &instruction_infos[low] : nullptr;\n',
        '}\n}\n'])
    (ROOT / 'src/instructions.cppm').write_text(''.join(info))

    operands, enumerants, instructions = [], [], []
    def sequence(items):
        offset = len(operands)
        for item in items:
            operands.append((indices[item['kind']], {'?': 1, '*': 2}.get(item.get('quantifier'), 0)))
        return offset, len(items)
    kind_rows = []
    categories = {'Id': 0, 'Literal': 1, 'ValueEnum': 2, 'BitEnum': 3, 'Composite': 4}
    for kind in kinds:
        start = len(enumerants)
        for entry in kind.get('enumerants', []):
            value = entry['value']
            value = int(value, 0) if isinstance(value, str) else value
            enumerants.append((value, *sequence(entry.get('parameters', []))))
        base, count = sequence([{'kind': k} for k in kind.get('bases', [])])
        special = {'LiteralString': 1, 'LiteralContextDependentNumber': 2, 'IdResult': 3,
                   'IdResultType': 4}.get(kind['kind'], 0)
        kind_rows.append((categories[kind['category']], special, start, len(enumerants)-start, base, count))
    seen = set()
    for inst in sorted(grammar['instructions'], key=lambda i: i['opcode']):
        if inst['opcode'] in seen:
            continue
        seen.add(inst['opcode'])
        instructions.append((inst['opcode'], *sequence(inst.get('operands', []))))
    schema = [NOTICE, '// Copyright 2014-2024 The Khronos Group Inc. SPDX-License-Identifier: MIT\n', 'export module spirvto:grammar;\nexport namespace spirvto::grammar {\n',
              'struct Operand { unsigned kind, quantifier; };\n',
              'struct Enumerant { unsigned value, offset, count; };\n',
              'struct Kind { unsigned category, special, offset, count, base, bases; };\n',
              'struct Instruction { unsigned opcode, offset, count; };\n']
    for typename, name, rows in [('Operand', 'operands', operands), ('Enumerant', 'enumerants', enumerants),
                                  ('Kind', 'kinds', kind_rows), ('Instruction', 'instructions', instructions)]:
        schema.append(f'inline constexpr {typename} {name}[] = {{\n')
        schema.extend('    {' + ', '.join(f'{v}u' for v in row) + '},\n' for row in rows)
        schema.append('};\n')
    schema.append('}\n')
    (ROOT / 'src/grammar.cppm').write_text(''.join(schema))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--upstream', type=Path)
    args = parser.parse_args()
    if args.upstream:
        generate(args.upstream)
    else:
        with tempfile.TemporaryDirectory(prefix='spirvto-') as temporary:
            path = Path(temporary)
            subprocess.run(['git', 'init', '-q', str(path)], check=True)
            subprocess.run(['git', '-C', str(path), 'fetch', '--depth=1', PIN['repository'], PIN['commit']], check=True)
            subprocess.run(['git', '-C', str(path), 'checkout', '-q', 'FETCH_HEAD'], check=True)
            generate(path)


if __name__ == '__main__':
    main()
