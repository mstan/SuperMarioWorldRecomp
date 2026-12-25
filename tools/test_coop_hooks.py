"""Native hook transfers preserve their generated frame and are idempotent."""
from apply_coop_hooks import apply, interpreted_entries, interpreted_coverage, unhooked

def main():
    required={0x01808c,0x018127}
    body='L_8127:\n    cpu_trace_block(cpu, 0x018127);\n'
    patched,found=apply(body,required)
    assert found=={0x018127}
    assert apply(patched,required)==(patched,found)
    assert 'SmwCoopNativeTail(cpu, target, _entry_s, _hrv)' in patched
    assert 'interp_tier_dispatch_tail' not in patched
    native = ('RecompReturn f(CpuState *cpu) {\n'
              '  L_B457_M1X1:\n    cpu_trace_block(cpu, 0x01B457);\n'
              '  L_B4B0_M1X1:\n    return 0;\n}\n')
    generated, _ = apply(native,{0x01b457})
    assert 'goto L_B4B0_M1X1;' in generated
    assert 'cpu->m_flag == 1 && cpu->x_flag == 1' in generated
    # A caller that falls through holds its own copy, with no block label.
    copied=('RecompReturn caller(CpuState *cpu) {\n'
            '  cpu_trace_func_entry(cpu, 0x009C9F, "caller");\n'
            '    cpu_trace_block(cpu, 0x009CA3);\n'
            '    cpu_aot_fetch(cpu, 0x9CA3u, 0x04u, true);\n'
            '    cpu_aot_fetch(cpu, 0x9CB0u, 0xE9u, true);\n'
            '    return 0;\n}\n')
    whole=copied+('RecompReturn entry(CpuState *cpu) {\n'
                  '  cpu_trace_func_entry(cpu, 0x009CB0, "entry");\n'
                  '    cpu_trace_block(cpu, 0x009CB0);\n'
                  '    cpu_aot_fetch(cpu, 0x9CB0u, 0xE9u, true);\n'
                  '    return 0;\n}\n')
    hooked, seen = apply(whole,{0x009cb0})
    assert seen=={0x009cb0} and hooked.count('SmwCoopGuestHook(cpu, 0x009CB0u)')==2
    assert apply(hooked,{0x009cb0})[0]==hooked
    assert unhooked(whole,{0x009cb0})=={0x009cb0} and not unhooked(hooked,{0x009cb0})
    # The same 16-bit address in another bank is a different routine.
    assert 'SmwCoop' not in apply(copied,{0x029cb0})[0]
    floor=interpreted_entries('{ 0x01808Cu, { NULL, NULL, NULL, NULL }, 0 },')
    assert not required-found-floor
    partial=interpreted_entries('{ 0x01808Cu, { NULL, fn, NULL, NULL }, 0 },')
    assert required-found-partial=={0x01808c}
    assert required-found-interpreted_entries('')=={0x01808c}
    owners={0xa21b:0xa1da,0xa28a:0xa1da}
    assert set(owners)<=interpreted_coverage('{0x00A1DAu,{NULL,NULL,NULL,NULL},0}',owners)
    assert not set(owners)&interpreted_coverage('{0x00A1DAu,{fn,NULL,NULL,NULL},0}',owners)
    assert not set(owners)&interpreted_coverage('',owners)
    print('co-op hooks: every copy, native local transfer, paired tail frame and idempotence passed')

if __name__=='__main__':main()
