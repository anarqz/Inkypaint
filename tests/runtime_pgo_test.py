# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright 2026 the ScarletNX contributors
"""The real runtime profile writer must survive _Exit, and its profile must be reusable."""
import argparse,os,pathlib,subprocess,tempfile
p=argparse.ArgumentParser();p.add_argument('--compiler',required=True);p.add_argument('--profdata',required=True)
a=p.parse_args();root=pathlib.Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory(prefix='snx-pgo-') as directory:
 d=pathlib.Path(directory);source=d/'program.c'
 source.write_text('''#include <stdlib.h>
#include "nx/runtime/profile.h"
__attribute__((noinline)) int work(int x) { return x & 1 ? 7 : 9; }
int main(void) { volatile int sum=0; for(int i=0;i<1000;i++) sum+=work(i);
snx_runtime_profile_write(); _Exit(sum==8000 ? 0 : 1); }
''')
 base=[a.compiler,'-O3','-I',str(root/'src'),str(source),str(root/'src/nx/runtime/profile.c')]
 def run(command,**kw):return subprocess.run(command,check=True,text=True,capture_output=True,**kw)
 run(base+['-fprofile-generate','-fprofile-update=atomic','-DSNX_RUNTIME_PGO_GENERATE=1','-o',str(d/'train')])
 raw=d/'runtime.profraw';env=dict(os.environ,LLVM_PROFILE_FILE=str(raw))
 run([str(d/'train')],env=env);assert raw.is_file() and raw.stat().st_size>0
 profile=d/'runtime.profdata';run([a.profdata,'merge','-o',str(profile),str(raw)])
 shown=run([a.profdata,'show','--all-functions',str(profile)]).stdout
 assert 'work' in shown and 'main' in shown
 run(base+['-fprofile-use='+str(profile),'-Werror=profile-instr-out-of-date','-o',str(d/'use')])
 later=d/'use.profraw';run([str(d/'use')],env=dict(os.environ,LLVM_PROFILE_FILE=str(later)))
 assert not later.exists()
 print('runtime PGO: IR profile flushed before _Exit, merged and reused without stale counters')
