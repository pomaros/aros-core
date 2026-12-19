#!/usr/bin/env python3
# Copyright (C) 2026 John KNIPPER <code@jkn.me>
# Licensed under the AROS Public License (APL) Version 1.1.
"""Exercise production FAT EXAMINE_OBJECT/FH/NEXT and FIB filling with modeled directory access."""
import argparse, hashlib, json, os, re, subprocess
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
 p=argparse.ArgumentParser(description=__doc__);p.add_argument('--out',required=True,type=Path);a=p.parse_args();out=a.out.resolve()
 if out.exists() or ROOT==out or ROOT in out.parents:p.error('use a fresh output outside source')
 fat=ROOT/'rom/filesys/fat';packet=fat/'packet.c';direntry=fat/'direntry.c';dos=ROOT/'compiler/include/dos/dos.h';dosextens=ROOT/'compiler/include/dos/dosextens.h';dos64=ROOT/'compiler/include/dos/dos64.h'
 inputs=[packet,direntry,dos,dosextens,dos64,fat/'fat_struct.h',fat/'fat_fs.h']
 d=read(dos);fib=d[d.index('#define MAXFILENAMELENGTH'):]
 fib=fib[:fib.index('\n',fib.index('#define FIBF_OTR_READ'))+1]
 definitions=(fib+defines(d,r'ERROR_(OBJECT_NOT_FOUND|NO_MORE_ENTRIES)')+defines(read(dosextens),r'ST_(ROOT|USERDIR|FILE)|ACTION_EXAMINE_(OBJECT|NEXT|FH)')
  +defines(read(dos64),r'ACTION_EXAMINE_\w+64')+defines(read(fat/'fat_struct.h'),r'ATTR_\w+|FAT_MAX_\w+')+defines(read(fat/'fat_fs.h'),r'DEBUG_NAMES'))
 s=read(packet);case=s[s.index('        case ACTION_EXAMINE_OBJECT:'):s.index('        case ACTION_FH_FROM_LOCK:')]
 r=read(direntry);fill=r[r.index('/* FAT has no object numbers'):r.index('LONG FillFIBFromDirEntry(')]+function(r,'LONG FillFIBFromDirEntry(')
 next_end='                ReleaseDirHandle(&dh, glob);\n\n                break;\n            }'
 # (name, file, production text, replacement, assertion that must fail)
 mutations=[
 ('object-key-collides','fill','return (((UQUAD)dir_cluster << 32) | dir_entry) + 2;','return (((UQUAD)dir_cluster << 32) | dir_entry) + 1;','fib.fib_ObjectKey==key(42,3)&&fib.fib_ActExtFlags==FIBEXTF_OBJECTKEY'),
 ('root-key','fill','gl == &sb->info->root_lock ? 1','gl == &sb->info->root_lock ? 0','res==DOSTRUE&&fib.fib_DirEntryType==ST_ROOT&&fib.fib_ObjectKey==1&&fib.fib_ActExtFlags==FIBEXTF_OBJECTKEY'),
 ('missing-key-flag','fill','fib->fib_ActExtFlags = FIBEXTF_OBJECTKEY;','fib->fib_ActExtFlags = 0;','fib.fib_ObjectKey==key(42,3)&&fib.fib_ActExtFlags==FIBEXTF_OBJECTKEY'),
 ('next-key-from-position','fill','fat_object_key(de->cluster, de->index)','fat_object_key(de->cluster, de->pos)','fib.fib_ObjectKey==obj.fib_ObjectKey&&fib.fib_ActExtFlags==FIBEXTF_OBJECTKEY'),
 ('narrow-size64','fill','fib->fib_Size64 = size;','fib->fib_Size64 = (LONG)size;','res==DOSTRUE&&fib.fib_Size64==0xfffffff0u&&fib.fib_Size==(LONG)0xfffffff0u'),
 ('blocks-round-down','fill','(((UQUAD)size + (sb->clustersize - 1))','(((UQUAD)size)','fib.fib_Size==1234&&fib.fib_Size64==1234&&fib.fib_NumBlocks64==8&&fib.fib_NumBlocks==8'),
 ('object64-size-kept','case','(pkt->dp_Type == ACTION_EXAMINE_OBJECT64 ||\n                         pkt->dp_Type == ACTION_EXAMINE_FH64) &&','0 &&','res==DOSTRUE&&fib.fib_Size64==0xfffffff0u&&fib.fib_Size==0'),
 ('next64-size-kept','case','pkt->dp_Type == ACTION_EXAMINE_NEXT64 &&','0 &&','res==DOSTRUE&&fib.fib_DiskKey==7&&fib.fib_Size==0&&fib.fib_Size64==0xfffffff0u'),
 ('next-size-lost','fill','ULONG size = AROS_LE2LONG(de->e.entry.file_size);','ULONG size = 0;','fib.fib_Size==1234&&fib.fib_Size64==1234&&fib.fib_NumBlocks64==8'),
 ('next-create-date','fill','ConvertFATDate(de->e.entry.write_date, de->e.entry.write_time,','ConvertFATDate(de->e.entry.create_date, de->e.entry.create_time,','fib.fib_Date.ds_Days==100&&fib.fib_Date.ds_Minute==200&&fib.fib_Protection==FIBF_ARCHIVE'),
 ('next-type-file','fill','        (attr & ATTR_DIRECTORY) ? ST_USERDIR : ST_FILE,','        ST_FILE,','res==DOSTRUE&&fib.fib_DiskKey==5&&fib.fib_DirEntryType==ST_USERDIR&&!strcmp(fib_name(&fib),"Sub Directory")&&fib.fib_ObjectKey==key(42,5)'),
 ('read-only-deletable','fill','fib->fib_Protection |= (FIBF_DELETE | FIBF_WRITE);','fib->fib_Protection |= FIBF_WRITE;','fib.fib_Protection==(FIBF_DELETE|FIBF_WRITE)&&fib.fib_Date.ds_Days==102&&fib.fib_ObjectKey==key(42,7)'),
 ('name-unclamped','fill','copylen = name_len <= 106 ? (int)name_len : 106;','copylen = name_len <= 106 ? (int)name_len : 105;','res==DOSTRUE&&fib.fib_DiskKey==9&&fib.fib_FileName[0]==106&&strlen(fib_name(&fib))==106&&fib.fib_Protection==0'),
 ('lost-cursor','case','fib->fib_DiskKey = dh.cur_index;','fib->fib_DiskKey = 9;','res==DOSTRUE&&!err&&fib.fib_DiskKey==3&&!strcmp(fib_name(&fib),"writer.txt")&&fib.fib_DirEntryType==ST_FILE'),
 ('lost-eof','case','err = ERROR_NO_MORE_ENTRIES;','err = ERROR_OBJECT_NOT_FOUND;','res==DOSFALSE&&err==ERROR_NO_MORE_ENTRIES&&fib.fib_DiskKey==9&&initialized==released&&!locked'),
 ('leaked-handle','case',next_end,'                break;\n            }','!locked&&own.access==EXCLUSIVE_LOCK&&initialized==released')]
 variants=[('actual',case,fill,None)]
 for name,where,old,new,assertion in mutations:
  text=case if where=='case' else fill
  assert text.count(old)==1,(name,text.count(old))
  variants.append((name,text.replace(old,new) if where=='case' else case,text.replace(old,new) if where=='fill' else fill,assertion))
 out.mkdir(parents=True);hashes={str(x.relative_to(ROOT)):hashlib.sha256(x.read_bytes()).hexdigest() for x in inputs}
 result={'result':'FAIL','scope':'production EXAMINE_OBJECT/FH/NEXT cases, fat_object_key, fill_fib_common, FillFIB and FillFIBFromDirEntry with modeled directory access; Native execution is separate','inputs':hashes,'cases':[]}
 try:
  for name,body,filling,assertion in variants:
   dd=out/name;dd.mkdir();(dd/'case.inc').write_text(body+'\n',encoding='latin-1');(dd/'direntry.inc').write_text(filling,encoding='latin-1');(dd/'definitions.inc').write_text(definitions,encoding='latin-1');exe=dd/'test'
   cmd=['clang','-std=gnu11','-g','-Wall','-Wextra','-Werror','-Wno-unused-function','-Wno-unused-parameter','-fsanitize=address,undefined','-I'+str(dd),str(HERE/'test.c'),'-o',str(exe)]
   b=subprocess.run(cmd,capture_output=True,text=True,timeout=30);(dd/'build.log').write_text(b.stdout+b.stderr)
   if b.returncode:raise RuntimeError(name+' build failed')
   q=subprocess.run([str(exe)],capture_output=True,text=True,timeout=10,env=dict(os.environ,ASAN_OPTIONS='detect_leaks=0:halt_on_error=1',UBSAN_OPTIONS='halt_on_error=1'));(dd/'output.txt').write_text(q.stdout+q.stderr)
   result['cases'].append({'case':name,'exit':q.returncode,'assertion':assertion})
   if assertion:
    prefix='Assertion failed: ('+assertion+'), function main, file '
    if q.returncode!=-6 or len(q.stderr.splitlines())!=1 or not q.stderr.startswith(prefix):raise RuntimeError(name+' did not fail its intended assertion')
   elif q.returncode or q.stderr or not q.stdout.startswith('PASS FAT examine'):raise RuntimeError('actual failed')
  if hashes!={str(x.relative_to(ROOT)):hashlib.sha256(x.read_bytes()).hexdigest() for x in inputs}:raise RuntimeError('inputs changed')
  result['result']='HOST_PASS'
 except Exception as e:result['error']=str(e)
 (out/'result.json').write_text(json.dumps(result,indent=2)+'\n');print(json.dumps({k:result[k] for k in ['result','error'] if k in result}));return result['result']!='HOST_PASS'
if __name__=='__main__':raise SystemExit(main())
