// SPDX-License-Identifier: MIT
#include "../compiler/binary_archive.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(int argc,char **argv) {
    assert(argc==2);
    const char *path=argv[1];
    uint8_t bytes[]={1,2,3,4};
    nm_func_const_t value={7,NM_FC_BOOL,{0}};
    nm_specialization spec={&value,1};
    nm_pipeline p[3]={0};
    for (unsigned i=0;i<3;i++) {
        value.bits[0]=i%2;
        assert(nm_pipeline_key(p+i,bytes,4,"test",i==2 ? "fs" : NULL,32,&spec));
        p[i].isa=p[i].metadata=bytes;
        p[i].isa_size=p[i].metadata_size=4;
    }
    p[2].fragment=bytes;
    p[2].fragment_size=4;
    assert(memcmp(p[0].key,p[1].key,32));
    assert(nm_archive_write(path,p,3));
    nm_archive a={0};
    assert(nm_archive_read(path,&a) && a.count==3);
    for (unsigned i=0;i<3;i++) {
        const nm_pipeline *q=nm_archive_find(&a,p[i].key);
        assert(q && !memcmp(q->isa,bytes,4) && !memcmp(q->metadata,bytes,4));
        if (i==2) assert(q->fragment_size==4 && !memcmp(q->fragment,bytes,4));
    }
    nm_archive_close(&a);
    uint8_t raw[1024],other[1024];
    FILE *f=fopen(path,"rb");
    assert(f);
    size_t n=fread(raw,1,sizeof(raw),f);
    assert(n && n<sizeof(raw) && !fclose(f));
    nm_pipeline reversed[]={p[2],p[1],p[0]};
    assert(nm_archive_write(path,reversed,3));
    reversed[0]=p[0];
    assert(!nm_archive_write(path,reversed,3));
    f=fopen(path,"rb");
    assert(f && fread(other,1,sizeof(other),f)==n && !memcmp(raw,other,n) && !fclose(f));
    // Every byte, including magic, device, version, lengths and bindings.
    for (size_t i=0;i<=2*n;i++) {
        memcpy(other,raw,n);
        if (i<n) other[i]^=0x80;
        size_t len=i<n ? n : i==2*n ? n+1 : i-n;
        other[n]=0;
        f=fopen(path,"wb");
        assert(f && fwrite(other,1,len,f)==len && !fclose(f));
        assert(!nm_archive_read(path,&a) && !a.storage);
    }
    printf("archive deterministic, duplicate rejected, %zu corrupt/truncated files rejected\n",2*n+1);
}
