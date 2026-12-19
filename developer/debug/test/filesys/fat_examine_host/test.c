/* Copyright (C) 2026 John KNIPPER. APL 1.1. */
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
typedef int32_t LONG;typedef uint32_t ULONG;typedef int16_t WORD;typedef uint16_t UWORD;typedef uint8_t UBYTE;
typedef uint64_t UQUAD;typedef uintptr_t IPTR;typedef void *APTR;typedef char *STRPTR;
struct DateStamp{LONG ds_Days,ds_Minute,ds_Tick;};
#define __WORDSIZE 64
/* The FileInfoBlock, its flags, ST_*, ACTION_*, errors, FAT attributes and
 * name lengths: the production definitions, extracted by run.py. */
#include "definitions.inc"
#define BADDR(p) ((void *)(p))
#define D(x) ((void)0)
#define DOSTRUE ((IPTR)-1)
#define DOSFALSE 0
#define FALSE 0
#define SHARED_LOCK (-2)
#define EXCLUSIVE_LOCK (-1)
#define AROS_LE2LONG(x) (x)
#define CopyMem(s,d,n) memmove((d),(s),(n))
struct GlobalLock{ULONG dir_cluster,dir_entry;LONG access;UBYTE attr;ULONG size;UBYTE name[FAT_MAX_LONG_FILENAME+2];};
struct FSInfo{struct GlobalLock root_lock;};
struct FSSuper{struct FSInfo *info;struct{struct DateStamp create_time;}volume;ULONG clustersize,clustersize_bits,cluster_sectors_bits;};
struct Globals{struct FSSuper *sb;};
struct ExtFileLock{struct GlobalLock *gl;struct{ULONG first_cluster;}ioh;};
struct FATDirEntry{UBYTE name[FAT_MAX_SHORT_NAME];UBYTE attr;UWORD create_time,create_date,write_time,write_date;ULONG file_size;};
struct DirEntry{struct FSSuper *sb;ULONG cluster,index,pos;union{struct FATDirEntry entry;}e;};
struct DirHandle{ULONG cluster,cur_index;};
struct Packet{LONG dp_Type;IPTR dp_Arg1,dp_Arg2;};

/* Directory cluster 42: short names, long names, attributes, sizes, dates. */
struct Row{ULONG index;const char *shortname,*longname;UBYTE attr;ULONG size;UWORD date,time;};
static char long_name[121];
static const struct Row rows[]={
 {3,"WRITER  TXT","writer.txt",ATTR_ARCHIVE,1234,100,200},
 {5,"SUBDIR     ","Sub Directory",ATTR_DIRECTORY,0,101,201},
 {7,"BIG     BIN",NULL,ATTR_READ_ONLY,0xfffffff0u,102,202},
 {9,"LONGNA~1   ",long_name,0,1,103,203}};
#define ROWS (sizeof(rows)/sizeof(*rows))
static unsigned initialized,released,locked;static LONG test_error,next_error;
static const struct Row *row_at(ULONG cluster,ULONG index){if(cluster!=42)return NULL;for(unsigned i=0;i<ROWS;++i)if(rows[i].index==index)return &rows[i];return NULL;}
static void entry_from(const struct Row *r,struct FSSuper *sb,struct DirEntry *de)
{
 memset(de,0,sizeof(*de));de->sb=sb;de->cluster=42;de->index=r->index;de->pos=r->index*32;
 memcpy(de->e.entry.name,r->shortname,FAT_MAX_SHORT_NAME);de->e.entry.attr=r->attr;de->e.entry.file_size=r->size;
 de->e.entry.write_date=r->date;de->e.entry.write_time=r->time;de->e.entry.create_date=1;de->e.entry.create_time=2;
}
static LONG TestLock(struct ExtFileLock *fl,struct Globals *glob){(void)fl;(void)glob;return test_error;}
static void InitDirHandle(struct FSSuper *sb,ULONG cluster,struct DirHandle *dh,int zero,struct Globals *glob){(void)sb;(void)glob;assert(!zero);dh->cluster=cluster;dh->cur_index=0xffffffffu;++initialized;}
static LONG ReleaseDirHandle(struct DirHandle *dh,struct Globals *glob){(void)dh;(void)glob;assert(released<initialized);++released;return 0;}
static LONG GetDirEntry(struct DirHandle *dh,ULONG index,struct DirEntry *de,struct Globals *glob)
{const struct Row *r=row_at(dh->cluster,index);if(!r)return ERROR_OBJECT_NOT_FOUND;entry_from(r,glob->sb,de);return 0;}
static LONG GetNextDirEntry(struct DirHandle *dh,struct DirEntry *de,struct Globals *glob)
{
 if(next_error)return next_error;
 for(ULONG i=dh->cur_index+1;i<16;++i){const struct Row *r=row_at(dh->cluster,i);if(r){dh->cur_index=i;entry_from(r,glob->sb,de);return 0;}}
 return ERROR_OBJECT_NOT_FOUND;
}
static void ConvertFATDate(UWORD date,UWORD time,struct DateStamp *ds,struct Globals *glob){(void)glob;ds->ds_Days=date;ds->ds_Minute=time;ds->ds_Tick=0;}
static LONG GetDirEntryShortName(struct DirEntry *de,STRPTR name,ULONG *len,struct Globals *glob)
{(void)glob;ULONG n=0;for(unsigned i=0;i<FAT_MAX_SHORT_NAME;++i)if(de->e.entry.name[i]!=' ')name[n++]=(char)de->e.entry.name[i];name[n]=0;*len=n;return 0;}
/* No long name: the short name stays, as names.c leaves it. */
static LONG GetDirEntryLongName(struct DirEntry *de,STRPTR name,ULONG *len)
{const struct Row *r=row_at(de->cluster,de->index);if(!r||!r->longname)return ERROR_OBJECT_NOT_FOUND;*len=(ULONG)strlen(r->longname);memcpy(name,r->longname,*len+1);return 0;}
/* Examining takes no lock, not even on an entry that is open exclusively. */
static LONG LockFile(ULONG c,ULONG e,LONG a,struct ExtFileLock **l,struct Globals *g){(void)c;(void)e;(void)a;(void)l;(void)g;++locked;return 0;}
static void FreeLock(struct ExtFileLock *fl,struct Globals *glob){(void)fl;(void)glob;++locked;}
#include "direntry.inc"
static void operation(struct Globals *glob,struct Packet *pkt,IPTR *result,LONG *error)
{
 IPTR res=DOSFALSE;LONG err=0;
 switch(pkt->dp_Type){
#include "case.inc"
 default:assert(!"packet");
 }
 *result=res;*error=err;
}
static const char *fib_name(struct FileInfoBlock *fib){return (const char *)&fib->fib_FileName[1];}
static UQUAD key(ULONG cluster,ULONG entry){return (((UQUAD)cluster<<32)|entry)+2;}
int main(void)
{
 memset(long_name,'n',120);
 struct FSInfo info={0};struct FSSuper sb={&info,{{7,8,9}},4096,12,3};struct Globals glob={&sb};
 info.root_lock.attr=ATTR_DIRECTORY;
 /* A file open for writing on entry 3; its published size is newer than
  * the entry it was examined from. */
 struct GlobalLock own={.dir_cluster=42,.dir_entry=3,.access=EXCLUSIVE_LOCK,.attr=ATTR_ARCHIVE,.size=1234,.name="\x0awriter.txt"};
 struct ExtFileLock file={.gl=&own},dir={.gl=&info.root_lock,.ioh={42}};
 struct FileInfoBlock fib,obj;struct Packet pkt;IPTR res;LONG err;
#define RESET() do{initialized=released=locked=0;test_error=next_error=0;memset(&fib,0xa5,sizeof(fib));}while(0)
#define RUN(type,lock) do{pkt=(struct Packet){type,(IPTR)(lock),(IPTR)&fib};operation(&glob,&pkt,&res,&err);}while(0)
 /* EXAMINE_OBJECT of an open file: lock fields, entry date, object key. */
 RESET();RUN(ACTION_EXAMINE_OBJECT,&file);
 assert(res==DOSTRUE&&!err&&fib.fib_DirEntryType==ST_FILE&&fib.fib_EntryType==ST_FILE&&!strcmp(fib_name(&fib),"writer.txt")&&fib.fib_FileName[0]==10);
 assert(fib.fib_Size==1234&&fib.fib_Size64==1234&&fib.fib_NumBlocks64==8&&fib.fib_NumBlocks==8);
 assert(fib.fib_ObjectKey==key(42,3)&&fib.fib_ActExtFlags==FIBEXTF_OBJECTKEY);
 assert(fib.fib_Date.ds_Days==100&&fib.fib_Date.ds_Minute==200&&fib.fib_DiskKey==0xfffffffflu);
 assert(fib.fib_Protection==FIBF_ARCHIVE&&!fib.fib_Comment[0]&&initialized==1&&released==1&&!locked);
 obj=fib;
 /* The root: key 1, the volume's date. */
 RESET();RUN(ACTION_EXAMINE_OBJECT,NULL);
 assert(res==DOSTRUE&&fib.fib_DirEntryType==ST_ROOT&&fib.fib_ObjectKey==1&&fib.fib_ActExtFlags==FIBEXTF_OBJECTKEY);
 assert(fib.fib_Date.ds_Days==7&&fib.fib_Date.ds_Minute==8&&fib.fib_Date.ds_Tick==9&&!initialized);
 /* Wide sizes: the 32-bit field is 0 from the 64-bit calls when it does not fit. */
 own.size=0xfffffff0u;
 RESET();RUN(ACTION_EXAMINE_FH,&file);assert(res==DOSTRUE&&fib.fib_Size64==0xfffffff0u&&fib.fib_Size==(LONG)0xfffffff0u);
 assert(fib.fib_NumBlocks64==(UQUAD)0x100000u*8);
 RESET();RUN(ACTION_EXAMINE_OBJECT64,&file);assert(res==DOSTRUE&&fib.fib_Size64==0xfffffff0u&&fib.fib_Size==0);
 RESET();RUN(ACTION_EXAMINE_FH64,&file);assert(res==DOSTRUE&&fib.fib_Size==0);
 own.size=1;RESET();RUN(ACTION_EXAMINE_OBJECT64,&file);assert(fib.fib_Size==1&&fib.fib_Size64==1&&fib.fib_NumBlocks64==8);
 own.size=0;RESET();RUN(ACTION_EXAMINE_OBJECT,&file);assert(fib.fib_Size64==0&&fib.fib_NumBlocks64==0);
 own.size=4097;RESET();RUN(ACTION_EXAMINE_OBJECT,&file);assert(fib.fib_NumBlocks64==16);
 /* EXAMINE_NEXT reads the directory entry, takes no lock, and gives the
  * key EXAMINE_OBJECT gave for the same object. */
 own.size=9999;
 RESET();fib.fib_DiskKey=0xffffffffu;RUN(ACTION_EXAMINE_NEXT,&dir);
 assert(res==DOSTRUE&&!err&&fib.fib_DiskKey==3&&!strcmp(fib_name(&fib),"writer.txt")&&fib.fib_DirEntryType==ST_FILE);
 assert(fib.fib_Size==1234&&fib.fib_Size64==1234&&fib.fib_NumBlocks64==8);
 assert(fib.fib_ObjectKey==obj.fib_ObjectKey&&fib.fib_ActExtFlags==FIBEXTF_OBJECTKEY);
 assert(fib.fib_Date.ds_Days==100&&fib.fib_Date.ds_Minute==200&&fib.fib_Protection==FIBF_ARCHIVE);
 assert(!locked&&own.access==EXCLUSIVE_LOCK&&initialized==released);
 /* A directory, then a read-only file without a long name, wide. */
 RUN(ACTION_EXAMINE_NEXT,&dir);
 assert(res==DOSTRUE&&fib.fib_DiskKey==5&&fib.fib_DirEntryType==ST_USERDIR&&!strcmp(fib_name(&fib),"Sub Directory")&&fib.fib_ObjectKey==key(42,5));
 RUN(ACTION_EXAMINE_NEXT,&dir);
 assert(res==DOSTRUE&&fib.fib_DiskKey==7&&!strcmp(fib_name(&fib),"BIGBIN")&&fib.fib_Size==(LONG)0xfffffff0u&&fib.fib_Size64==0xfffffff0u);
 assert(fib.fib_Protection==(FIBF_DELETE|FIBF_WRITE)&&fib.fib_Date.ds_Days==102&&fib.fib_ObjectKey==key(42,7));
 fib.fib_DiskKey=5;RUN(ACTION_EXAMINE_NEXT64,&dir);
 assert(res==DOSTRUE&&fib.fib_DiskKey==7&&fib.fib_Size==0&&fib.fib_Size64==0xfffffff0u);
 /* A name longer than a FileInfoBlock holds is cut at 106 characters. */
 RUN(ACTION_EXAMINE_NEXT,&dir);
 assert(res==DOSTRUE&&fib.fib_DiskKey==9&&fib.fib_FileName[0]==106&&strlen(fib_name(&fib))==106&&fib.fib_Protection==0);
 /* End of the directory: the cursor stays, the handle is released. */
 RUN(ACTION_EXAMINE_NEXT,&dir);
 assert(res==DOSFALSE&&err==ERROR_NO_MORE_ENTRIES&&fib.fib_DiskKey==9&&initialized==released&&!locked);
 /* Other failures. */
 RESET();fib.fib_DiskKey=3;next_error=218;RUN(ACTION_EXAMINE_NEXT,&dir);
 assert(res==DOSFALSE&&err==218&&fib.fib_DiskKey==3&&released==1);
 RESET();test_error=218;RUN(ACTION_EXAMINE_NEXT,&dir);assert(res==DOSFALSE&&err==218&&!initialized&&!released);
 RESET();test_error=218;RUN(ACTION_EXAMINE_OBJECT,&file);assert(res==DOSFALSE&&err==218&&!initialized);
 puts("PASS FAT examine: object keys, wide sizes, entry metadata, cursor, errors and cleanup");return 0;
}
