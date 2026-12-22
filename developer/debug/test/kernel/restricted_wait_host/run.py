#!/usr/bin/env python3
# Copyright (C) 2026 John KNIPPER <code@jkn.me>
# Licensed under the AROS Public License (APL) Version 1.1.
"""Actual restricted park/wake, native scheduler and run list locks modeled on HOST; HOST only."""
import argparse,hashlib,json,os,re,subprocess
from pathlib import Path
HERE=Path(__file__).resolve().parent
ROOT=HERE.parents[4]
def read(path):return path.read_text(encoding='latin-1')
def function(text,signature):
 start=text.index(signature);end=text.index('{',start)+1;depth=1
 while depth:
  depth+=(text[end]=='{')-(text[end]=='}');end+=1
 return text[start:end]+'\n'
def defines(text,pattern):
 lines=[l for l in text.splitlines() if re.match(r'#define ('+pattern+r')\b',l)]
 assert lines,pattern;return '\n'.join(lines)+'\n'
def main():
 p=argparse.ArgumentParser(description=__doc__);p.add_argument('--out',type=Path,required=True);a=p.parse_args();out=a.out.resolve()
 if out.exists() or ROOT in out.parents:p.error('fresh output outside source required')
 source=ROOT/'arch/aarch64-apple/kernel/kernel_scheduler.c';generic=ROOT/'arch/aarch64-native/kernel/kernel_scheduler.c';restricted=ROOT/'arch/aarch64-apple/kernel/restricted.c'
 tasks=ROOT/'compiler/include/exec/tasks.h';platform=ROOT/'arch/aarch64-native/exec/exec_platform.h';etask=ROOT/'rom/exec/etask.h';tls=ROOT/'arch/aarch64-apple/kernel/task_tls.h'
 constants=defines(read(tasks),r'T[FS]_\w+|TASKAFFINITY_\w+')+defines(read(platform),r'TS_UNSPIN|TS_THAW')+defines(read(etask),r'IETF_\w+')+defines(read(tls),r'AROS_TASK_PARK\w*')
 # The Apple scheduler unit as it is built: its hooks, the native SMP
 # scheduler it includes, then the park control and the controller queries.
 s=read(source);g=read(generic);r=read(restricted)
 include='#include "../../aarch64-native/kernel/kernel_scheduler.c"\n'
 native=g[g.index('#define DSCHED(x)'):g.index('#else /* !__AROSEXEC_SMP__ */')]+'#endif /* __AROSEXEC_SMP__ */\n'
 apple=s[s.index('#define CORE_SCHEDULER_BUG'):];assert apple.count(include)==1;actual=apple.replace(include,native)
 actual+=''.join(function(r,name) for name in ['static uint64_t r_wait_microseconds(', 'static void r_clear_deadline(', 'static void r_clear_wait(', 'static void r_complete_wait(', 'static void r_deliver_wait(', 'static void r_expire_waits(', 'void AROSAppleRestrictedExpireWaits('])
 actual+=function(r,'static void r_cancel_waiters(struct RestrictedDomain *domain)')+function(r,'static int r_wake_channel(')+function(r,'static int64_t r_suspend_channel(')
 actual+='static int payload(struct Restricted *r,struct AROSAppleRuntimeFrame *frame,struct Task *task,struct ExceptionContext *context,unsigned svc) { unsigned cpu=payload_cpu;switch(svc) {\n'
 start=r.index('        case AROS_RESTRICTED_THREAD_INFO:');end=r.index('        case AROS_RESTRICTED_YIELD:',start)
 actual+=r[start:end]+'default:return 0;} }\n'
 setters=[ROOT/'rom/task'/f'{name}.c' for name in ('SetTaskAffinity','SetTaskChildAffinity')]
 platform_smp=ROOT/'arch/aarch64-apple/exec/exec_platform_smp.h'
 adapter=read(platform_smp)
 actual+=adapter[adapter.index('#define EXEC_AFFINITY_RESCHEDULE'):adapter.index('} while (0)',adapter.index('#define EXEC_AFFINITY_RESCHEDULE'))+len('} while (0)')]+'\n'
 actual+=read(HERE/'affinity.inc')
 for setter in setters:
  body=read(setter).split('    AROS_LIBFUNC_INIT',1)[1].split('    AROS_LIBFUNC_EXIT',1)[0]
  actual+='static BOOL '+setter.stem+'(struct Task *task, APTR affinity) {\n'+body+'}\n'
 unpark_locks='            KrnSpinLock(&PrivExecBase(base)->TaskReadySpinLock,NULL,SPINLOCK_MODE_WRITE);\n            KrnSpinLock(&PrivExecBase(base)->TaskWaitSpinLock,NULL,SPINLOCK_MODE_WRITE);\n            if (task->tc_State==TS_WAIT) {'
 unpark_unlocks='            KrnSpinUnLock(&PrivExecBase(base)->TaskWaitSpinLock);\n            KrnSpinUnLock(&PrivExecBase(base)->TaskReadySpinLock);\n        }\n    }\n    ok=1;'
 woken='/* It waited: before the ready tasks of its priority */\n                core_EnqueueWoken(task);'
 variants=[('actual',actual,None,None)]
 # (name, production text, replacement, assertion that must fail, function)
 controls=[
 ('wake-before-migrate','EXEC_AFFINITY_RESCHEDULE(owner, cur);','KrnScheduleCPU(cur);','posted[1]==1 && !posted[3]','live_affinity'),
 ('keep-excluded-owner','!core_AffinityMatch(task, cpumask)','FALSE','cpus[1].idle && task.tc_State==TS_READY && posted[3]==1','live_affinity'),
 ('lose-sole-migrant','if (!newtask && departing)','if (FALSE && departing)','cpus[1].idle && task.tc_State==TS_READY && posted[3]==1','live_affinity'),
 ('affinity-halted-only','#define EXEC_CPU_ONLINE(cpu) ((online >> (cpu)) & 1U)','#define EXEC_CPU_ONLINE(cpu) 1','!SetTaskAffinity(&task,&target) && aff_task==0xb','live_affinity'),
 ('observe-moves','if (mode==AROS_PLACE_OBSERVE) return head;', '', 'cpus[0].this==&ctl && c->candidates==1 && !c->offers','pair_policy'),
 ('pair-expired','now-a->at>16000 || now-b->at>16000','now-a->at>32000 || now-b->at>32000','cpus[0].this==&ctl && !c->candidates && !c->offers','pair_policy'),
 ('pair-priority','!peer || peer->tc_Node.ln_Pri!=head->tc_Node.ln_Pri','!peer','cpus[0].this==&ctl && !c->candidates && !c->offers','pair_policy'),
 ('pair-bypass-woken','(IETF_WOKEN|IETF_FREEZE_PENDING)','IETF_FREEZE_PENDING','cpus[0].this==&ctl && !c->candidates && !c->offers','pair_policy'),
 ('pair-no-affinity','!core_AffinityMatch(peer,1U<<cpu) || restricted_park(peer,FALSE)','restricted_park(peer,FALSE)','cpus[0].this==&ctl && !c->candidates && !c->offers','pair_policy'),
 ('early-expiry','now<r->wait_deadline','0', 'task.tc_State==TS_WAIT && !slot.wait_result && timed_waiters==1','timeouts'),
 ('late-wake-wins','r_wait_clock()>=r->wait_deadline','r_wait_clock()>r->wait_deadline','frame.x[0]==2 && slot.wake_generation==1 && !timed_waiters','timeouts'),
 ('deadline-count-leak','__atomic_sub_fetch(&timed_waiters,1,__ATOMIC_RELEASE);','(void)0;', 'task.tc_State==TS_READY && slot.wait_result==2 && slot.wait_pending && !timed_waiters','timeouts'),
 ('duration-wrap','frame->x[1]>UINT64_MAX-now','0','payload(&slot,&frame,&task,&context,AROS_RESTRICTED_WAIT_FOR)==1 && !frame.x[0] && !timed_waiters','timeouts'),
 ('repeat-wait-delivery','frame->x[0]=r->wait_result;\n        r_clear_wait(r);','frame->x[0]=r->wait_result;','frame.x[0]==2 && !slot.wait_pending && !slot.wait_result','timeouts'),
 ('expiry-lifts-suspension','if (AROSAppleRestrictedSetWait(r->owner,r->owner_context,0))','if (AROSAppleRestrictedCancelPark(r->owner,r->owner_context))','task.tc_State==TS_WAIT && AROSAppleRestrictedWaitState(&task,&context)==13 && slot.wait_result==2 && !timed_waiters','timeouts'),
 ('wake-clears-suspension','wait ? 0 : AROS_TASK_PARK_WAIT','wait ? 0 : AROS_TASK_PARK_REASONS','task.tc_State==TS_WAIT && AROSAppleRestrictedWaitState(&task,&context)==13','suspension'),
 ('resume-clears-wait','suspend ? 0 : AROS_TASK_PARK_SUSPEND','suspend ? 0 : AROS_TASK_PARK_REASONS','task.tc_State==TS_WAIT && AROSAppleRestrictedWaitState(&task,&context)==7','suspension'),
 ('nested-resume','!resume || prior>1','!resume','slot.suspend_count==1 && task.tc_State==TS_WAIT && !posted_total()','suspension'),
 ('missing-preempt','kick=(unsigned)GetIntETask(task)->iet_CpuNumber;','(void)0;','posted[1]==1 && task.tc_State==TS_RUN && AROSAppleRestrictedWaitState(&task,&context)==9','suspension'),
 ('schedule-ignores-park','else if ((task->tc_State == TS_RUN) && CORE_SCHEDULER_PARK(task, FALSE))','else if (0)','cpus[1].idle && task.tc_State==TS_WAIT && AROSAppleRestrictedWaitState(&task,&context)==13','suspension'),
 ('switch-ignores-park','if ((newState == TS_READY) && CORE_SCHEDULER_PARK(task, TRUE))','if (0)','cpus[1].this==&high && task.tc_State==TS_WAIT && AROSAppleRestrictedWaitState(&task,&context)==7','interleavings'),
 ('cancel-keeps-suspension','0,AROS_TASK_PARK_REASONS','0,AROS_TASK_PARK_WAIT','slot.suspend_count==0 && task.tc_State==TS_READY && !execution.park_flags','suspension'),
 ('suspend-count-wrap','if (!resume && prior==UINT32_MAX)','if (0)','r_suspend_channel(&domain,17,0)==-1 && slot.suspend_count==UINT32_MAX && !execution.park_flags','suspension'),
 ('false-parked-observation','(flags&AROS_TASK_PARKED) && state==TS_WAIT','(flags&AROS_TASK_PARKED)','AROSAppleRestrictedWaitState(&task,&context)==3','native_signal'),
 ('lost-wake-after-thaw','GetIntETask(task)->iet_FrozenState=TS_READY;','(void)0;','iet_task.iet_FrozenState==TS_READY','ownership'),
 ('stale-wake-generation','frame->x[0]!=r->wake_generation ||','','payload(&slot,&frame,&task,&context,AROS_RESTRICTED_WAIT)==1 && !frame.x[0] && !execution.park_flags','generations'),
 ('generation-overflow',' || r->wake_generation==UINT64_MAX) continue;',') continue;','!r_wake_channel(&domain,17) && slot.wake_generation==UINT64_MAX','generations'),
 ('foreign-domain','r->domain!=domain || r->state!=R_LIVE || r->service.channel!=channel ||\n            !r->owner || !r->owner_context || r->wake_generation==UINT64_MAX','r->state!=R_LIVE || r->service.channel!=channel ||\n            !r->owner || !r->owner_context || r->wake_generation==UINT64_MAX','!r_wake_channel(&other,17) && !r_wake_channel(&domain,18)','generations'),
 ('wake-before-save','execution->park_flags=0;','execution->park_flags=AROS_TASK_PARK_WAIT;','task.tc_State==TS_READY && on_list(&task,&host_exec.TaskReady) && !execution.park_flags','interleavings'),
 ('missing-park-ack','if (commit) {\n        execution->park_flags|=AROS_TASK_PARKED;\n        task->tc_SigWait=0;','if (commit) {','AROSAppleRestrictedWaitState(&task,&context)==7','interleavings'),
 ('native-signal-bypass','if (CORE_SCHEDULER_PARK(newtask, TRUE))','if (0)','cpus[1].idle && task.tc_State==TS_WAIT && AROSAppleRestrictedWaitState(&task,&context)==7','native_signal'),
 ('foreign-context','restricted_context(task)!=context ||','','!AROSAppleRestrictedSetWait(&task,&foreign,1) && !execution.park_flags','ownership'),
 ('woken-marker-missing',woken,woken.replace('core_EnqueueWoken','core_EnqueueReadyFirst'),'iet_task.iet_FreezeFlags&IETF_WOKEN','placement'),
 ('woken-at-tail',woken,woken.replace('core_EnqueueWoken(task);','__atomic_fetch_or(&GetIntETask(task)->iet_FreezeFlags,IETF_WOKEN,__ATOMIC_RELEASE);Enqueue(&base->TaskReady,&task->tc_Node);'),'ready_is(5,&high,&task,&peer_a,&peer_b,&low)','placement'),
 ('kick-busy-cpu','!(online&(1U<<cpu)) || !AROSCPUIdle(cpu) ||','!(online&(1U<<cpu)) ||','posted[3]==1 && !posted[1] && !posted[2] && !(cpus[0].flags&F_SWITCH)','kicks'),
 ('kick-ignores-affinity','!AROSCPUIdle(cpu) ||\n            !core_AffinityMatch(task,1U<<cpu)','!AROSCPUIdle(cpu)','posted[3]==1 && !posted[1] && !posted[2] && !(cpus[0].flags&F_SWITCH)','kicks'),
 ('no-kick','else if (kick<AROS_APPLE_SMP_MAX_CPUS) krnIPIPost(kick,IPI_SCHEDULE);','else if (0) krnIPIPost(kick,IPI_SCHEDULE);','task.tc_State==TS_READY && on_list(&task,&host_exec.TaskReady) && !execution.park_flags && posted[1]==1','interleavings'),
 ('no-local-switch','kick=idle>=0 ? (unsigned)idle : self;','kick=idle>=0 ? (unsigned)idle : AROS_APPLE_SMP_MAX_CPUS;','!posted_total() && (cpus[0].flags&F_SWITCH) && task.tc_State==TS_READY','kicks'),
 ('ignore-capacity','capacity=AROSCPUCapacity(cpu);','capacity=512;','idle_cpu_for(&task,0)==3','wake_placement'),
 ('forget-previous','capacity==best_capacity && (int)cpu==last','capacity==best_capacity && 0','idle_cpu_for(&task,0)==3 && iet_task.iet_CpuNumber==3','wake_placement'),
 ('wrong-lock-order',unpark_locks,unpark_locks.replace('TaskReadySpinLock','TaskXSpinLock').replace('TaskWaitSpinLock','TaskReadySpinLock').replace('TaskXSpinLock','TaskWaitSpinLock'),'!(held_mask>>lock->rank)','KrnSpinLock'),
 ('unlocked-wait-list',unpark_locks+'\n',unpark_locks.split('\n')[0]+'\n'+unpark_locks.split('\n')[2]+'\n','n->host_list && locked_for_write(n->host_list)','Remove'),
 ('unmasked-park-control','unsigned int masks=EXEC_IRQFIQ_DISABLE();\n    self=','unsigned int masks=0;\n    self=','cpus[host_cpu].irq','KrnSpinLock')]
 for name,old,new,assertion,fn in controls:
  assert actual.count(old)==1,(name,actual.count(old));variants.append((name,actual.replace(old,new),assertion,fn))
 # The Wait list lock is also given back only where it was taken.
 v=dict((n,b) for n,b,*_ in variants);assert v['unlocked-wait-list'].count(unpark_unlocks)==1
 variants=[(n,b.replace(unpark_unlocks,unpark_unlocks.replace('            KrnSpinUnLock(&PrivExecBase(base)->TaskWaitSpinLock);\n','')) if n=='unlocked-wait-list' else b,x,f) for n,b,x,f in variants]
 out.mkdir(parents=True);inputs=[*setters,platform_smp,HERE/'affinity.inc',source,generic,ROOT/'arch/aarch64-apple/include/aros/apple/placement.h',restricted,tasks,platform,etask,tls,HERE/'test.c',Path(__file__),ROOT/'arch/aarch64-apple/include/aros/apple/restricted.h']
 hashes={str(p.relative_to(ROOT)):hashlib.sha256(p.read_bytes()).hexdigest() for p in inputs}
 result={'result':'FAIL','scope':__doc__,'source_commit':subprocess.check_output(['git','rev-parse','HEAD'],cwd=ROOT,text=True).strip(),'dirty_inputs':bool(subprocess.check_output(['git','status','--porcelain','--']+[str(p) for p in inputs],cwd=ROOT)),'inputs':hashes,'records':[]}
 try:
  for name,body,assertion,fn in variants:
   dest=out/name;dest.mkdir();(dest/'actual.inc').write_text(body,encoding='latin-1');(dest/'constants.inc').write_text(constants,encoding='latin-1');binary=dest/'test'
   # The scheduler runs here with tracing disabled.
   (dest/'stalltrace.h').write_text('#define core_Trace(event,task,state,flags) ((void)0)\n')
   cmd=['clang','-std=gnu11','-O1','-g','-Wall','-Wextra','-Werror','-Wno-unused-function','-Wno-unused-variable','-Wno-unused-parameter','-fno-strict-aliasing','-fsanitize=address,undefined','-I'+str(dest),'-I'+str(ROOT/'arch/aarch64-apple/include'),str(HERE/'test.c'),'-o',str(binary)]
   build=subprocess.run(cmd,capture_output=True,text=True,timeout=60);(dest/'compile.log').write_text(build.stdout+build.stderr)
   if build.returncode:raise RuntimeError(name+' compile')
   run=subprocess.run([str(binary)],capture_output=True,text=True,timeout=10,env=dict(os.environ,ASAN_OPTIONS='detect_leaks=0:halt_on_error=1',UBSAN_OPTIONS='halt_on_error=1'))
   (dest/'run.log').write_text(run.stdout+run.stderr);result['records'].append({'name':name,'exit':run.returncode,'assertion':assertion})
   if assertion:
    prefix='Assertion failed: ('+assertion+'), function '+fn+', file '
    if run.returncode!=-6 or len(run.stderr.splitlines())!=1 or not run.stderr.startswith(prefix):raise RuntimeError(name+' did not fail intended assertion')
   elif run.returncode or run.stderr or 'PASS wait' not in run.stdout:raise RuntimeError('baseline failed')
  if hashes!={str(p.relative_to(ROOT)):hashlib.sha256(p.read_bytes()).hexdigest() for p in inputs}:raise RuntimeError('inputs changed')
  result['result']='HOST_PASS'
 except Exception as e:result['error']=str(e)
 (out/'result.json').write_text(json.dumps(result,indent=2)+'\n');print(json.dumps({k:result[k] for k in ['result','error'] if k in result}));return result['result']!='HOST_PASS'
if __name__=='__main__':raise SystemExit(main())
