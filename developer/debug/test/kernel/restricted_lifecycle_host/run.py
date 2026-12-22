#!/usr/bin/env python3
# Copyright (C) 2026 John KNIPPER <code@jkn.me>
# Licensed under the AROS Public License (APL) Version 1.1.
"""Extract actual slot transitions; HOST serialized interleavings, not SMP proof."""
import argparse
import hashlib
import json
from pathlib import Path
import signal
import subprocess

HERE=Path(__file__).resolve().parent
ROOT=HERE.parents[4]
SOURCE=ROOT/'arch/aarch64-apple/kernel/restricted.c'

def body(text,name):
    start=text.index('static ',text.index(name)-40)
    end=text.index('{',text.index(name));depth=1;end+=1
    while depth:
        depth+=(text[end]=='{')-(text[end]=='}');end+=1
    return text[start:end]+'\n'

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--out',type=Path,required=True)
    a=p.parse_args();out=a.out.resolve()
    if out.exists() or ROOT in out.parents:p.error('use a fresh output outside source')
    out.mkdir(parents=True)
    source=SOURCE.read_text()
    actual=''.join(body(source,name) for name in ['r_clear_deadline(struct Restricted *r)', 'r_clear_wait(struct Restricted *r)', 'r_cancel_waiters(struct RestrictedDomain *domain)', 'r_code_storage(size_t','r_code_pc(const','r_backing(const struct','r_execution_alias(struct','r_domain_slot(uintptr_t','r_domain_link(struct','r_domain_forget(struct','r_domain_lookup(uint64_t','r_shared_operation(struct','r_domain_retire(struct','r_domain_lifecycle(struct','r_slot_bucket(uintptr_t','r_slot_link(struct','r_slot_unlink(struct','r_slot(uintptr_t','r_allocate(void','r_tables_need(struct','r_table_transfer(struct','r_range_tables(uint64_t','r_thread_addresses(struct','r_thread_forget(struct','r_lifecycle(struct','r_close(struct','r_claim_reap(struct','r_owned_sp(const','r_stack_sp(const','r_stack_bounds(struct'])
    adapter=SOURCE.with_name('restricted_service.h')
    actual=next(line for line in adapter.read_text().splitlines() if line.startswith('#define AROS_RESTRICTED_DYNAMIC_BASE '))+'\n'+actual
    mapping=ROOT/'rom/kernel/mapping/mapping.c'
    text=mapping.read_text()
    begin=text.index('struct KrnMappingPage *KrnMappingPageAt(')
    actual=text[begin:text.index('\n}',begin)+2]+'\n'+actual
    variants=[('actual',actual)]
    for name,old,new in [
        ('lost-wait-accounting','state->waits+=r->wait_pending!=0','state->waits+=0'),
        ('lost-suspend-accounting','state->suspended_threads+=r->suspend_count!=0','state->suspended_threads+=0'),
        ('lost-timed-accounting','state->timed_waits=__atomic_load_n(&timed_waiters,__ATOMIC_RELAXED)','state->timed_waits=0'),
        ('fixed-code-cap','!bytes || bytes>UINT32_MAX','!bytes || bytes>R_PAGE || bytes>UINT32_MAX'),
        ('wrong-shared-cache-owner','a->region.shared->pages[a->region.shared_first+page]!=backing','0'),
        ('wrong-region-cache-owner','p->physical!=backing','0'),
        ('ignored-shared-offset','pages[a->region.shared_first+page]!=backing','pages[page]!=backing'),
        ('ignored-backing-offset','page+=a->region.mapping.chunk_offset;',''),
        ('wrong-code-alias','(const unsigned char *)d->code+(va-AROS_RESTRICTED_CODE)','(const unsigned char *)d->code'),
        ('stack-page-above-sp','(sp-1)&~(uint64_t)(R_PAGE-1)','sp&~(uint64_t)(R_PAGE-1)'),
        ('stack-requires-read','space,page,KMAP_WRITE,','space,page,KMAP_READ,'),
        ('stack-reservation-ignored','&reservation) && !physical;','&reservation) && 0;'),
        ('stack-identity-only','&reservation) && !physical;','&reservation);'),
        ('stack-alignment-ignored','if (!sp || (sp&15))','if (!sp)'),
        ('exception-stack-ignored','if (r->fault_active || r->exception_active)','if (r->fault_active)'),
        ('fixed-stack-limit','sp<=r->stack_address+r->stack_bytes','sp<=r->stack_address+R_PAGE'),
        ('short-thread-interval','r->address_span=span','r->address_span=AROS_RESTRICTED_THREAD_STRIDE'),
        ('reaping-interval-reuse','p->domain==domain && base<','p->state!=R_REAPING && p->domain==domain && base<'),
        ('foreign-table-transfer','d->owner_context!=context)) d=NULL;','0)) d=NULL;'),
        ('table-overlap','(uintptr_t)c->pages<(uintptr_t)old->pages+old->count*R_PAGE','0'),
        ('wrong-table-shortage','count-available : 0','count : 0'),
        ('domain-not-unlinked','if (*link) *link=d->next;','',),
        ('fixed-domain-cap','if (!d || d->state!=R_FREE','unsigned count=0;for (struct RestrictedDomain *p=restricted_domains;p;p=p->next) if (++count>=4) return 0;\n    if (!d || d->state!=R_FREE'),
        ('foreign-shared-close','b->owner_context!=context','0'),
        ('stale-shared-handle','(*link)->handle!=p->handle','0'),
        ('foreign-shared-release','b->releaser_context==context','1'),
        ('wrong-active-stack','if (r->fault_active || r->exception_active)','if (r->exception_active)'),
        ('guard-stack-bound','sp>r->stack_address &&','sp>=r->stack_address &&'),
        ('wrong-native-bounds','fault ? r->fault_address : r->stack_address','r->stack_address'),
        ('shared-tls-address','r->fault_address+r->fault_bytes+R_PAGE','AROS_RESTRICTED_TLS'),
        ('shared-domain-release','r->domain->state!=R_REAPING || r->domain->threads!=1','r->domain->state!=R_REAPING'),
        ('shared-domain-close','(!r->domain->managed && r->domain->threads!=1)','0'),
        ('undrained-space','!AROSRestrictedSpaceClose(&r->domain->space)','0'),
        ('thread-unmap-ack','!r_unmap_thread(r)','0'),
        ('stale-domain-handle','d->space.handle==handle','1'),
        ('foreign-domain-close','d->state!=R_LIVE || d->owner_context!=context','d->state!=R_LIVE'),
        ('early-domain-retire','if (d->threads) return 0;','if (0) return 0;'),
        ('undrained-region','a->region.space && !AROSRestrictedRegionDetach(&a->region)','0'),
        ('domain-stopped-by-thread','if (!r->domain->managed) AROSRestrictedSpaceStop','if (1) AROSRestrictedSpaceStop'),
        ('live-peer-snapshot','r->snapshot_data=!r->domain->managed || (r->domain->closing && r->domain->threads==1);','r->snapshot_data=1;'),
        ('open-domain-snapshot','r->domain->closing && r->domain->threads==1','r->domain->threads==1'),
        ('duplicate-reap','owned->state=R_REAPING;',''),
        ('wrong-publisher','r->owner!=task','0'),
        ('wrong-context','r->owner_context!=context','0'),
        ('wrong-releaser','r->releaser_context!=context','0'),
        ('early-reuse','r->state!=R_FREE || r->next || !r->storage_bytes ||\n            r_slot((uintptr_t)r) ||','!r->storage_bytes ||'),
        ('stale-slot-index','if (*link) *link=r->index_next;',''),
        ('unreleased-root','if (d->root) r_asid_release(d->root);',''),
        ('thread-not-unlinked','if (*link) *link=r->next;',''),
        ('fixed-thread-cap','uint64_t offset=0;','unsigned count=0;for (struct Restricted *p=restricted_slots;p;p=p->next) if (++count>=16) return 0;\n    uint64_t offset=0;'),
        ('undrained-release','r_close(owned)','1'),
    ]:
        assert actual.count(old)==1,old
        variants.append((name,actual.replace(old,new)))
    result={'result':'FAIL','scope':__doc__,'source_commit':subprocess.check_output(
        ['git','rev-parse','HEAD'],cwd=ROOT,text=True).strip(),'inputs':{},'variants':[]}
    for path in [SOURCE,adapter,mapping,ROOT/'arch/aarch64-apple/include/aros/apple/restricted.h',HERE/'test.c',Path(__file__).resolve()]:
        result['inputs'][str(path)]=hashlib.sha256(path.read_bytes()).hexdigest()
    try:
        for name,code in variants:
            folder=out/name;folder.mkdir();(folder/'actual.inc').write_text(code)
            binary=folder/'test'
            command=['clang','-std=c11','-g','-O1','-fsanitize=address,undefined',
                '-I'+str(folder),'-I'+str(ROOT/'arch/aarch64-apple/include'),str(HERE/'test.c'),'-o',str(binary)]
            build=subprocess.run(command,capture_output=True,text=True,timeout=30)
            (folder/'build.log').write_text(build.stdout+build.stderr)
            if build.returncode:raise RuntimeError(name+' compilation failed')
            run=subprocess.run([str(binary)],capture_output=True,text=True,timeout=10)
            (folder/'run.log').write_text(run.stdout+run.stderr)
            result['variants'].append({'name':name,'exit':run.returncode,'command':command})
            if 'Sanitizer' in run.stderr or 'runtime error:' in run.stderr:
                raise RuntimeError(name+' sanitizer failure')
            if name=='actual':
                if run.returncode:raise RuntimeError('baseline failed')
            elif run.returncode!=-signal.SIGABRT or 'assert' not in run.stderr.lower():
                raise RuntimeError(name+' did not trip an assertion')
        result['result']='HOST_PASS'
    except Exception as error:result['error']=str(error)
    (out/'result.json').write_text(json.dumps(result,indent=2)+'\n')
    print(json.dumps({'result':result['result'],'error':result.get('error')}))
    return int(result['result']!='HOST_PASS')

if __name__=='__main__':raise SystemExit(main())
