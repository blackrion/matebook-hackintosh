# SPDX-License-Identifier: MIT
"""Prepare diagnostic sources and flags separately so profiling never changes the scan binary."""
import json
from pathlib import Path
import shlex
import sys

build, out = map(Path, sys.argv[1:])
out.mkdir(exist_ok=True)
header = r'''
#include <time.h>
#include <unistd.h>
#include <stdio.h>
#define MARK(stage) fprintf(stderr, "%d %ld %s\n", getpid(), (long)clock(), stage)
'''
def instrument(src, name):
    code = src.read_text()
    if name == 'brw_nir.c':
        macro = (src.parent / 'brw_private.h').read_text().split('#define BRW_NIR_PASS(')[1].split('\n\n')[0]
        macro = macro.replace('NIR_PASS(this_progress', 'clock_t start_pass = clock(); NIR_PASS(this_progress')
        macro = macro.replace('if (this_progress)', r'if (clock()-start_pass >= 100) fprintf(stderr, "%d %ld pass:%s\n", getpid(), (long)(clock()-start_pass), #pass); if (this_progress)')
        code = code.replace('#include "brw_private.h"', '#include "brw_private.h"\n#undef BRW_NIR_PASS\n#define BRW_NIR_PASS(' + macro)
    if name == 'test_quartzcore_corpus.c':
        code = code.replace('#include <sys/wait.h>', '#include <sys/wait.h>\n#include <sys/resource.h>')
        code = code.replace('pid_t pid = waitpid(-1,&status,0);', r"""
    struct rusage use;
    pid_t pid = wait4(-1,&status,0,&use);
    if (pid > 0)
        fprintf(stderr,"%d %ld end\n",pid,
                (long)((use.ru_utime.tv_sec+use.ru_stime.tv_sec)*1000000L+
                       use.ru_utime.tv_usec+use.ru_stime.tv_usec));""")
    if name == 'brw_shader.cpp':
        code = code.replace('if (s.last_scratch > 0) {', r"""
   fprintf(stderr, "%d %u scratch:%u:%u\n", getpid(), s.last_scratch,
           s.nir->scratch_size, s.dispatch_width);
   if (s.last_scratch > 0) {""")
    if name == 'test_quartzcore_corpus.c':
        code = code.replace('m.strided_callbacks = true;', r"""
                    m.strided_callbacks = true;
                    if (getenv("NM_MPS_CALLS")) {
                        for (unsigned h=0; h<=m.helper_count; h++) {
                            const nm_air_module_t *fn = h ? m.helpers+h-1 : &m;
                            fprintf(stderr, "body %u %u %u %u %s\n", ordinal, h,
                                    fn->inst_count, fn->block_count, m.values[fn->kernel_fn_val_id].name);
                            for (unsigned j=0; j<fn->inst_count; j++) {
                                const nm_bc_inst_t *op = fn->insts+j;
                                if (op->kind!=NM_OP_CALL || op->subop>=m.first_param_val_id) continue;
                                const nm_bc_value_t *v = m.values+op->subop;
                                if (v->helper_index || strstr(v->name, ".MTL_VISIBLE_FN_REF"))
                                    fprintf(stderr, "call %u %u %u %u %s\n",ordinal,h,v->helper_index,v->body_index,v->name);
                            }
                        }
                    }""")
    lines = []
    for line in code.splitlines():
        for call, stage in [('brw_assign_regs(s,','color'), ('brw_schedule_instructions_pre_ra(s,','schedule'),
                            ('brw_allocate_registers(s,','RA'), ('brw_postprocess_nir_opts(pt);','opts'),
                            ('brw_preprocess_nir(compiler,','pre'), ('= nm_lower_cs(','lower'),
                            ('= brw_compile(compiler,','backend')]:
            if call in line:
                line = f'MARK("{stage}");\n{line}\nMARK("/{stage}");'
        if 'alarm(retry ?' in line:
            line = 'fprintf(stderr,"%d %ld entry:%u\\n",getpid(),(long)clock(),ordinal);\n' + line
        lines.append(line)
    (out/name).write_text(header + '\n'.join(lines) + '\n')

for e in json.loads((build/'compile_commands.json').read_text()):
    src = build/e['file']
    if src.name in ('brw_nir.c','brw_shader.cpp','brw_compile_cs.cpp'):
        instrument(src, src.name)
        cmd = shlex.split(e['command'])
        # Keep Mesa's per-file flags but use the same compiler wrappers as stage 1.
        first = next(i for i, arg in enumerate(cmd) if arg.startswith('-'))
        (out/(src.name+'.rsp')).write_text(shlex.join(cmd[first:cmd.index('-MD')]))
for path in ('compiler/air_to_intel.c','tests/test_quartzcore_corpus.c'):
    src = Path('native-metal')/path
    instrument(src, src.name)
