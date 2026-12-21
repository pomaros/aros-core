#!/usr/bin/env python3
# Copyright (C) 2026, John KNIPPER <code@jkn.me>.
# Distributed under the AROS Public License 1.1.
"""What a layer hides from the layers behind it, across a geometry batch.

A committed geometry batch (screen scale, IPrefs font re-apply,
FitWindowLayout) installs a new visibleshape in every layer of the screen and
frees the old one. The occlusion of an opaque layer must follow: it once was a
second pointer to visibleshape, left naming the freed region, and the layer's
deletion freed that 16-byte region again ("[MM] Attempt to free 16 bytes ...
The chunk does not belong to a pool" in input.device).

Production code under test: layer creation's occlusion setup
(createlayertaglist.c), OCCLUDESHAPE()/IS_TRANSLUCENT() (layers_intern.h),
PrepareLayerRegions/InstallPreparedLayerFields/ReleasePreparedLayerRegions
(preparedregions.c), _FreeLayer (basicfuncs.c) and the graphics region code.
Exec memory is a host substitute built with AddressSanitizer, so a double
free or a read of a freed region fails the run.
Usage: occlusionbatch_host.py [--source CORE_CHECKOUT]
"""
import argparse
from pathlib import Path
import re
import subprocess
import sys
import tempfile

parser = argparse.ArgumentParser()
parser.add_argument('--source', type=Path)
args = parser.parse_args()
root = (args.source or Path(__file__).resolve().parents[4]).resolve()

# Region algebra, its pool allocator and the host exec substitutes come from
# the region fixture of the prepared-region test.
fixture = root/'developer/debug/test/intuition/preparedregions_host.py'
ns = {'__name__': 'region_fixture', '__file__': str(fixture)}
saved = sys.argv
sys.argv = [str(fixture), '--source', str(root)]
exec(fixture.read_text().split('mutations=')[0], ns)
sys.argv = saved
read, strip = ns['read'], ns['strip']

def function(text, signature):
    start = text.index(signature)
    depth, end = 1, text.index('{', start) + 1
    while depth:
        depth += {'{': 1, '}': -1}.get(text[end], 0)
        end += 1
    return text[start:end] + '\n'

intern = read('rom/hyperlayers/layers_intern.h')
macros = ''.join(line + '\n' for line in intern.splitlines()
    if re.match(r'#define (IL|INTFLAG_TRANSLUCENT|IS_TRANSLUCENT|OCCLUDESHAPE)\b', line))
if macros.count('#define') != 4:
    raise ValueError('layers_intern.h macros not found')

create = read('rom/hyperlayers/createlayertaglist.c')
first = create.index('    if (NULL == (l->visibleshape = NewRegion()))')
last = create.index('    l->visible = visible;', first)
occlusion = ('static int create_occlusion(struct Layer *l)\n{\n' + create[first:last] +
    '    return 1;\nfailexit:\n    return 0;\n}\n')
freelayer = function(read('rom/hyperlayers/basicfuncs.c'),
    'void _FreeLayer(struct Layer * l, struct LayersBase *LayersBase)')

layers = r'''
#ifndef MEMF_NO_EXPUNGE
#define MEMF_NO_EXPUNGE 0
#endif
struct Layer_Info; struct BitMap;
struct ClipRect { struct ClipRect *Next; struct BitMap *BitMap; ULONG Flags; };
struct Layer { struct Rectangle bounds; WORD Width,Height; UWORD Flags;
 struct Region *shape,*visibleshape,*VisibleRegion,*DamageList,*shaperegion;
 struct ClipRect *ClipRect,*_cliprects,*SuperSaveClipRects; struct Layer *parent,*front;
 struct Layer_Info *LayerInfo; };
/* Both names of the occlusion field, so the test also builds the old code. */
struct IntLayer { struct Layer lay; void *shapehook; ULONG intflags; struct BitMap *surface;
 union { struct Region *occludeshape, *translucentshape; };
 struct Region *compshape,*inputshape; };
struct Layer_Info { struct Layer *check_lp; };
struct LayersBase { void *lb_ClipRectPool; };
#define LAYERUPDATING 2
#define IS_VISIBLE(l) ((l)->Flags&1)
#define CR_SHAREDBITMAP 4
static void FreeBitMap(struct BitMap *b){(void)b;assert(!"no bitmap in this test");}
static void _AccountSurface(struct Layer *l,ULONG n,struct LayersBase *b){(void)l;(void)n;(void)b;}
'''

main = r'''
static struct Region *rect(int x,int y,int w,int h){struct Region*r=NewRegion();assert(r);
 struct Rectangle b={x,y,x+w-1,y+h-1};assert(OrRectRegion(r,&b));return r;}
static struct Layer *make(struct Layer_Info *li,int x,int y,int w,int h,int translucent,struct Layer *front){
 struct IntLayer *il=AllocMem(sizeof(*il),0);struct Layer *l;assert(il);l=&il->lay;
 l->bounds=(struct Rectangle){x,y,x+w-1,y+h-1};l->Width=w;l->Height=h;l->Flags=1;
 l->LayerInfo=li;l->front=front;if(translucent)il->intflags|=INTFLAG_TRANSLUCENT;
 l->shape=rect(x,y,w,h);l->VisibleRegion=rect(0,0,32,32);l->DamageList=NewRegion();assert(l->DamageList);
 assert(create_occlusion(l));assert(SetRegion(l->shape,l->visibleshape));return l;}
static void check(struct Layer *l){
 struct Region *o=OCCLUDESHAPE(l);
 if(IS_TRANSLUCENT(l))assert(o&&o!=l->visibleshape&&!o->RegionRectangle);
 else assert(o==l->visibleshape);
}
int main(void){
 struct LayersBase base={(void*)1};struct Layer_Info li;struct Layer *ls[3];int pass,i;
 NEWLIST(&gfx.ChunkPoolList);gfx.regionpool=(void*)1;
 ls[2]=make(&li,6,6,10,10,1,NULL);ls[1]=make(&li,2,2,12,12,0,ls[2]);ls[0]=make(&li,0,0,32,32,0,ls[1]);
 ls[0]->Flags=0;li.check_lp=ls[0];
 for(i=0;i<3;i++)check(ls[i]);
 /* pass 0 rolls back, passes 1 and 2 commit (a second batch after the first) */
 for(pass=0;pass<3;pass++){
  struct PreparedLayer p[3];struct LayerGeometryRefusal refusal={0};
  struct LayerGeometryRequest req[]={{ls[1],{(WORD)(3+pass),4,(WORD)(16+pass),17},NULL,0,NULL}};
  memset(p,0,sizeof p);for(i=0;i<3;i++)p[i].layer=ls[i];
  assert(PrepareLayerRegions(p,3,req,1,&refusal,&base));
  InstallPreparedLayerFields(p,3,FALSE);
  if(!pass)InstallPreparedLayerFields(p,3,TRUE);
  ReleasePreparedLayerRegions(p,3,pass!=0,&base);
  for(i=0;i<3;i++)check(ls[i]);
 }
 for(i=0;i<3;i++)_FreeLayer(ls[i],&base);
 assert(!live&&!locks);
 printf("PASS occlusion follows visibleshape through rolled back and committed batches; layers freed once\n");
 return 0;
}
'''

source = (ns['prefix'].split('struct Layer_Info;')[0] + layers + macros + ns['chunks'] +
    ns['protos'] + ns['intheader'] + ns['intregions'] + ns['bodies'] + ns['public'] +
    ns['prepared'] + ns['builder'] + occlusion + freelayer + main)
with tempfile.TemporaryDirectory() as tmp:
    c, exe = Path(tmp)/'occlusionbatch.c', Path(tmp)/'occlusionbatch'
    c.write_text(source)
    built = subprocess.run(['clang', '-std=gnu11', '-g', '-fsanitize=address,undefined',
        '-fno-omit-frame-pointer', str(c), '-o', str(exe)], capture_output=True, text=True, timeout=60)
    if built.returncode:
        sys.exit('compile failed:\n' + built.stderr)
    run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    sys.stdout.write(run.stdout)
    if run.returncode:
        sys.stderr.write(run.stderr)
        sys.exit('FAIL occlusion test exit %d' % run.returncode)
print('SOURCE', root)
