#!/usr/bin/env python3
"""Install SMW host-renderer ownership and optional gameplay policy hooks.
Generated banks are never edited manually. Hooks are idempotent and every
required site must exist; an unsupported generator change fails the build.
"""
import argparse
from pathlib import Path
import re

PCS = (0x02A82E, 0x01B844, 0x01AC7C, 0x02D076, 0x03B8A8, 0x02A204, 0x019E93, 0x019F5A,
       0x02A916, 0x02AFB3, 0x029B0C, 0x029B12, 0x02A2BE, 0x00E49A, 0x01F76C,
       0x02FA83, 0x00E9C8,
       # Turns of the small effects (src/smw_wide_effects.c): start and end.
       0x02903D, 0x029046, 0x0299F1, 0x02ADC9, 0x028B6E,
       0x029398, 0x029049, 0x0299DF, 0x02ADC5, 0x028B74)
# Tests against the native picture: branch, and where its straight-line code
# starts. An entry point may begin a block anywhere between the two.
BRANCHES = {0x00E9A5: 0x00E9A1, 0x00FD5E: 0x00FD5A, 0x00FE56: 0x00FE4A, 0x01C5B2: 0x01C5AE,
            0x028AF9: 0x028AF5, 0x028D0F: 0x028CFF, 0x028D59: 0x028D4F, 0x028D99: 0x028D8B,
            0x028E2B: 0x028E20, 0x028E2F: 0x028E2D, 0x028EAC: 0x028EA1, 0x028EEC: 0x028EE1,
            0x028F39: 0x028F2F, 0x028FED: 0x028FDD, 0x02922B: 0x029221, 0x02970C: 0x029701,
            0x029755: 0x02974A, 0x0297BC: 0x0297B2, 0x029842: 0x029838, 0x029A31: 0x029A29,
            0x02AE81: 0x02AE5B, 0x02AE8D: 0x02AE83}
# The normal sprite dispatcher is currently certified LLE-only. Its interpreter
# boundaries are always armed; instrument them too if a future generator emits it.
OPTIONAL_PCS = (0x0180AF, 0x0180B2)
MARKER = '/*SMW-HOST*/'
def apply(text):
    if '/*WS-' in text:
        raise SystemExit('Legacy widescreen hooks found; regenerate with snesrecomp/tools/regen_project.py --project-root . before building')
    # Replace our old hook text when rebuilding, preserving generator lines.
    text = re.sub(r'^[ \t]*/\*SMW-HOST\*/ \{[^\n]* \}\r?\n', '', text, flags=re.M)
    text = re.sub(r' /\*SMW-HOST\*/ \{[^\n]*? \}', '', text)
    found = set()
    out = []
    name = ''
    block = ''
    for line in text.splitlines(keepends=True):
        m = re.match(r'RecompReturn (\w+)\(CpuState', line)
        if m: name = m[1]
        m = re.search(r'cpu_trace_block\(cpu, 0x([0-9A-F]+)\)', line)
        if m: block = m[1]
        hook = None
        if block == '02A8D8' and 'cpu_trace_block' in line:
            # LoadShooter tail-jumps into this list loop. An adaptive full-list
            # sweep must not leave a nested JSR frame that resumes past its
            # terminator. Match the interpreter hook without changing native
            # allocation or reducing generated execution coverage.
            if name == 'SprXXX_LoadShooter_M1X1':
                tail = 'goto L_AB78_M1X1;'
            elif name in ('ParseLevelSpriteList_M1X1', 'ParseLevelSpriteList_Entry2_M1X1'):
                tail = ('extern RecompReturn SprXXX_LoadShooter_M1X1(CpuState *); '
                        'cpu->host_return_valid = _hrv; '
                        'cpu_tailcall_inherit_return_context(_entry_s, _hrv); '
                        'RecompReturn _tc = SprXXX_LoadShooter_M1X1(cpu); '
                        'RecompStackPop(); return _tc;')
            else:
                raise SystemExit(f'Unsupported shooter continuation owner: {name}')
            out.append(line)
            out.append('    /*SMW-HOST*/ { extern int SmwRendererShooterTail(CpuState *); '
                       f'if (SmwRendererShooterTail(cpu)) {{ {tail} }} }}\n')
            found.add('shooter_tail')
            continue
        if block == '01A7EB' and 'if (cpu->_flag_Z == 1)' in line and '$A7F7' in line:
            out.append('    /*SMW-HOST*/ { extern void SmwRendererGuestHook(CpuState *, uint32_t); SmwRendererGuestHook(cpu, 0x01A7F3u); }\n')
            found.add('player_contact')
        if block == '00E482' and 'if (cpu->_flag_C == 1)' in line and 'goto L_E49F' in line:
            out.append('    /*SMW-HOST*/ { extern void SmwRendererGuestHook(CpuState *, uint32_t); SmwRendererGuestHook(cpu, 0x00E498u); }\n')
            found.add('player_cull')
        if 'ExtSpr0D_Baseball' in name and 'if (cpu->_flag_Z == 1)' in line and 'goto L_A287' in line:
            out.append('    /*SMW-HOST*/ { extern void SmwRendererGuestHook(CpuState *, uint32_t); SmwRendererGuestHook(cpu, 0x02A27Eu); }\n')
            found.add('baseball_cull')
        if block == '019E3C' and 'if (cpu->_flag_Z == 0)' in line and 'goto L_9E93' in line:
            out.append('    /*SMW-HOST*/ { extern void SmwRendererGuestHook(CpuState *, uint32_t); SmwRendererGuestHook(cpu, 0x019E6Du); }\n')
            found.add('wing_cull')
        if block == '02A823' and 'if (cpu->_flag_N == 1)' in line:
            out.append('    /*SMW-HOST*/ { extern void SmwRendererGuestHook(CpuState *, uint32_t); SmwRendererGuestHook(cpu, 0x02A826u); }\n')
            found.add('frontier')
        if block and re.match(r'\s*if \(cpu->_flag_[ZNCV] == [01]\)', line):
            for pc, start in BRANCHES.items():
                if start <= int(block, 16) <= pc:
                    out.append(f'    /*SMW-HOST*/ {{ extern void SmwRendererGuestHook(CpuState *, uint32_t); SmwRendererGuestHook(cpu, 0x{pc:06X}u); }}\n')
                    found.add(pc)
        # Both public entries emit the same horizontal cull: the generic
        # entry includes LDY in its block, while FireballEntry starts after it.
        if block in ('02A1A4', '02A1A7') and 'if (cpu->_flag_Z == 0)' in line:
            out.append('    /*SMW-HOST*/ { extern void SmwRendererGuestHook(CpuState *, uint32_t); SmwRendererGuestHook(cpu, 0x02A1BEu); }\n')
            found.add('fireball')
        for pc in PCS + OPTIONAL_PCS:
            if f'cpu_trace_block(cpu, 0x{pc:06X});' in line:
                hook = f'SmwRendererGuestHook(cpu, 0x{pc:06X}u)'
                found.add(pc)
        if 'GetDrawInfo' in name and 'cpu_write8' in line and '0x15c4 + (uint32)cpu->X' in line:
            hook = 'SmwRendererDrawInfo(cpu)'
            found.add('draw')
        if 'ProcessNormalSprites_GetNormalSpriteOAMIndex' in name and 'cpu_write8' in line and '0x15ea + (uint32)cpu->X' in line:
            hook = 'SmwRendererGuestHook(cpu, 0x0180E5u)'
            found.add('sprite_allocation')
        if hook:
            symbol = hook.split('(')[0]
            declaration = ('CpuState *cpu, uint32_t pc' if symbol.endswith('GuestHook') else 'CpuState *cpu')
            line = line.rstrip('\r\n') + f' {MARKER} {{ extern void {symbol}({declaration}); {hook}; }}\n'
        out.append(line)
    return ''.join(out), found

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--gen-dir', default='src/gen')
    args = parser.parse_args()
    found = set()
    paths = sorted(Path(args.gen_dir).glob('*.c'))
    if not paths: raise SystemExit('No generated banks; run snesrecomp/tools/regen_project.py --project-root . first')
    updates = []
    for path in paths:
        text = path.read_text(encoding='utf-8')
        changed, hits = apply(text)
        found |= hits
        if changed != text: updates.append((path, changed))
    missing = set(PCS) | set(BRANCHES) | {'draw', 'fireball', 'frontier', 'wing_cull', 'sprite_allocation', 'baseball_cull', 'player_cull', 'player_contact', 'shooter_tail'}
    missing -= found
    if missing: raise SystemExit(f'Missing required renderer hook sites: {missing}')
    for path, changed in updates: path.write_text(changed, encoding='utf-8', newline='\n')
    print(f'SMW host hooks: {len(found)} sites, {len(updates)} banks updated')

if __name__ == '__main__': main()
